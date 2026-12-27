# Interaction patterns library

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported)

After reading this you can use the qb-core interaction patterns — request/reply, scatter-gather,
discovery, saga, pub/sub, supervision, resilience, streaming, routing, idempotency, aggregation and
run-time creation on another core — to compose actor conversations without hand-writing correlation,
timeout or cancellation logic.

This page is the **catalogue** of the three pattern pages: what qb already ships, entry by entry. [Actor patterns](./patterns.md) is the **reference** — the shapes the engine supports and why they work — and [the patterns cookbook](../6_guides/patterns_cookbook.md) is the **recipes**.

**Prerequisites:** [Writing actors with `qb::Actor`](./actor.md), [qb-io coroutines](../3_qb_io/coroutines.md) — **See also:** [Actor patterns](./patterns.md), [Event messaging](./messaging.md), [The engine](./engine.md)

---

## Overview

The patterns library is a header-only set of free functions and helper types layered over the public
`qb::Actor` / `qb::ScopedCoroContext` kernel. The kernel holds no pattern logic of its own; every
pattern composes only public primitives
(`qb/src/qb/core/patterns.h:14-15`, `qb/src/qb/core/patterns/request.h:6-8`).

Include the whole library through one umbrella header:

```cpp
#include <qb/patterns.h>   // pulls Actor.h + VirtualCore.h + core/patterns.h

using namespace qb::time_literals;   // needed for the 500ms / 2s / 10s literals used below
```
<!-- src: qb/src/qb/patterns.h:18-21; qb/src/qb/system/time.h:118-120 (inline namespace qb::time_literals) -->

> **Every timeout in this page's snippets is a chrono literal** (`500ms`, `2s`, `10s`). Those suffixes
> are not available by default — `qb::time_literals` is an inline namespace inside `qb` that re-exports
> `std::chrono_literals`, so a snippet compiles only with `using namespace qb::time_literals;`
> (or `std::chrono_literals`) in scope. The snippets below omit the line for brevity; add it once per
> translation unit. Without it the error is `no matching literal operator for call to 'operator""ms'`.

`qb/patterns.h` is self-sufficient: it includes `core/Actor.h`, `core/VirtualCore.h` (which has
carried the Actor template implementation since 3.0 — it was `core/Actor.tpp` through 2.6.0) and
`core/patterns.h` (`qb/src/qb/patterns.h:18-21`). The narrower
`#include <qb/core/patterns.h>` pulls the twelve module headers but assumes the Actor template
implementation is already visible (`qb/src/qb/core/patterns.h:28-39`); the test suite includes
`<qb/core/patterns.h>` alongside `<qb/actor.h>`
(`qb/tests/core/shared/ProbeResponders.h:29-30`).

### The model the library assumes

Every pattern is built on three kernel facts. Read the actor and coroutine docs for the full model;
this page only states what the patterns depend on.

- **Single-writer actors.** Each actor runs on one `VirtualCore` thread; its handlers and the
  coroutines it spawns execute cooperatively on that thread, so the per-core state these patterns
  hold (quorum tallies, dedup caches, breaker state) needs no locking
  (`qb/src/qb/core/patterns/scatter.h:155-157`, `qb/src/qb/core/patterns/idempotency.h:85-87`).
- **`ScopedCoroContext` carries the actor's id and cancellation scope.** A coroutine launched with
  `Actor::spawn(...)` receives a `qb::ScopedCoroContext` (`qb/src/qb/core/Actor.h:1527-1529`);
  inside `onInit()` or any handler you obtain the same context from `Actor::context()`
  (`qb/src/qb/core/Actor.h:1583`, `:2488-2492`). The context exposes the safe send surface
  (`push`, `push_to`, `broadcast`, `id`, `time` from `CoroContext`,
  `qb/src/qb/core/Actor.h:1732,1752,1764,1773,1780,1788`) plus the scope token and cancellation-aware `sleep`
  (`qb/src/qb/core/Actor.h:2369-2370,2382-2386,2410-2412`). **Never capture `this` past a `co_await`** — capture by
  value (`qb/src/qb/core/Actor.h:1531-1533`).
- **Correlation via `CorrelatedEvent`.** A reply is routed back to its waiting coroutine by a
  `correlation_id` carried at a fixed base-class offset. `qb::CorrelatedEvent` holds that id
  (`qb/src/qb/core/Event.h:877-878`); `qb::AskEvent` derives from it for the request/response API
  (`qb/src/qb/core/Actor.h:1802`);
  `qb::PingEvent` / `qb::RequireEvent` derive from it for
  discovery (`qb/src/qb/core/Event.h:900,919`). Because the id sits at a uniform offset, the
  per-core continuation registry can deliver a reply even to an actor that is still *Activating*
  (inside `onInit()`), so the whole library works during init
  (`qb/src/qb/core/Event.h:870-874`).

### Cancellation, timeout and failure — the common contract

These behaviours are uniform across the awaitable patterns and are not repeated per family below:

- **Cancel-on-kill.** When an actor is killed/destroyed its scope token is cancelled; any pattern
  parked on a cancellation-aware wait wakes within the next loop iteration and throws
  `qb::io::async::cancelled_error` (`qb/src/qb/core/Actor.h:1520-1524`).
- **Timeouts throw.** A relative `qb::duration` timeout that elapses throws
  `qb::io::async::timeout_error`. A `timeout <= 0` waits indefinitely (until reply or kill)
  (`qb/src/qb/core/patterns/request.h:317-321`).
- **A timeout costs the same whatever the others pending.** It is a deadline of the core's own
  clock: arming it puts it in the core's list, in order, when at most 4 of the list's deadlines fall
  after it -- requests that share one timeout, with or without one longer request armed before them,
  O(1) --, and in a red-black tree that the deadline itself carries otherwise -- a shorter timeout, a
  deadline `ask_by` propagates --, in O(log n) of the n deadlines pending on the core; a reply disarms
  it at the same cost, and nothing is allocated (since 3.4, Huly QB-1284; an arm used to walk back
  over every later deadline of the core) (`qb/src/qb/core/detail/deadline_order.h:62-175`).
- **No teardown residual.** A cross-core ask leaves nothing for LeakSanitizer to report: qb's
  pattern tests run with it on in the `sanitize` lane (3.4, Huly QB-1246), where this page used to
  advise running them with leak detection off (`qb/tests/core/system/coroutine/ask-patterns.cpp:37-38`).

---

## Request / reply (`request.h`)

**Solves:** a typed, awaitable round-trip to one actor — send a request, suspend, resume with the
response — without writing a reply handler that demultiplexes by hand.

A single event type round-trips the whole exchange. Derive your event from `qb::Request<Resp>`: the
base supplies the `response` slot and the `AskEvent` correlation id, you add the request fields
(`qb/src/qb/core/patterns/request.h:75-79`). The exchange type must satisfy `ask_event_type`
(derives from `qb::AskEvent`, copyable — it is copied per attempt by `ask_retry` and per target by
`ask_all`) (`qb/src/qb/core/patterns/request.h:51-52`).

### Public API

| Symbol | Signature | Source |
|---|---|---|
| `qb::Request<Resp>` | `struct Request : qb::AskEvent { using response_type = Resp; Resp response{}; }` | `request.h:75-79` |
| `qb::ask` | `ask_operation<E> ask(ScopedCoroContext ctx, ActorId target, E req, qb::duration timeout)` | `request.h:335-339` |
| `qb::ask_operation<E>` | the exchange as an awaitable in the awaiting frame — `co_await` yields `E`; converts to `task<E>` (rvalue) | `request.h:111-189` |
| `qb::ask<E>` (emplace) | `ask_emplace_operation<E, Args...> ask(ScopedCoroContext ctx, ActorId target, qb::duration timeout, Args... args)` — `E` explicit, the request is constructed in the pipe slot | `request.h:368-372` |
| `qb::ask_emplace_operation<E, Args...>` | the emplace form's operation — holds the arguments, builds `E` in the slot at `await_suspend()` | `request.h:202-279` |
| `qb::answer` | `void answer(Actor &self, E &e, Fn &&fn) noexcept(noexcept(e.response = std::forward<Fn>(fn)(e)))` | `request.h:488-495` |
| `qb::deadline` | `struct deadline { std::uint64_t at_ns{0}; }` | `request.h:382-384` |
| `qb::deadline_at` | `deadline deadline_at(qb::mono_time when) noexcept` (since 3.4) | `request.h:398-402` |
| `qb::deadline_in` | `deadline deadline_in(ScopedCoroContext ctx, qb::duration dur) noexcept` | `request.h:405-408` |
| `qb::remaining` | `qb::duration remaining(deadline dl, ScopedCoroContext ctx) noexcept` | `request.h:411-416` |
| `qb::ask_by` | `task<E> ask_by(ScopedCoroContext ctx, ActorId target, E req, deadline dl)` | `request.h:440-448` |
| `qb::ask_by<E>` (emplace) | `task<E> ask_by(ScopedCoroContext ctx, ActorId target, deadline dl, Args... args)` | `request.h:455-462` |

- `ask` stamps a fresh correlation id, `push_to`s the request, and `co_await`s a single custom
  awaiter that handles correlation, timeout and cancel-on-kill with no detached helper
  (`request.h:335-339`). Returns `task<E>` resolving to the filled response event; throws
  `timeout_error` / `cancelled_error` (`request.h:316-326`).
- `ask<E>(ctx, target, timeout, args...)` is the **emplace** form (`request.h:368-372`): `E` is named
  explicitly and the request is constructed from `args` directly in the outgoing pipe slot —
  `ctx.push_to<E>(target, args...)` returns the slot, and only the correlation id is stamped after.
  Every `qb::Event` is cache-line aligned, so the by-value form moves a ≥ 64-byte object twice
  before it reaches the pipe (the caller's temporary into the operation, the operation into the slot),
  and the first of those copies reads back with 16-byte loads the header fields the constructor
  just wrote with narrow stores — a store-forwarding stall on every ask (`request.h:356-363`).
  `Args` are taken **by value** and moved: a `task` is lazy, so a reference parameter would name the
  caller's temporaries at a moment they may already be gone (`request.h:348-350`). Prefer it when
  the request is built from a handful of values; keep the by-value form for a request you already
  hold (retry loops, fan-out). `ask_by<E>(ctx, target, dl, args...)` is its deadline twin
  (`request.h:455-462`).
  Every one of these pattern coroutines opens with `qb::io::async::pin_frame_copy(req)`: clang older than 22 lays
  a never-written by-value parameter out at the wrong alignment on x86-64 Linux and Intel macOS (LLVM
  issue 159571) — the shield, and the rule for a coroutine of your own, are in
  [the coroutine chapter](../3_qb_io/coroutines.md) (`request.h:286`, `coroutine/utils.h:404`). `qb::ask` itself
  is no coroutine since 3.2: it returns the exchange as an awaitable that lives in the awaiting frame —
  `ask_operation<E>` holds the context, the target, the request and the timeout, engages the `ask_awaiter` in
  place at `await_suspend()` and hands the reply over with one move (`request.h:111-189`, the emplace form's
  `ask_emplace_operation` at `request.h:202-279`). Nothing is sent until it is awaited, a cancelled scope sends
  nothing, and it converts to `task<E>` (rvalue) where a task is needed — `task<E> t = qb::ask(...)`, an
  `emplace_back` into a `std::vector<task<E>>` (the `ask_all` shape), while the variadic `when_all` / `when_any` /
  `race` and `coro_with_timeout` take it as is (`combinators.h:66`). What that removed, per ask: a pooled frame
  allocated and freed, two coroutine transitions and two 64-byte moves of the reply — the ask-cost probe's round
  trip went 45.3 → 35.5 ns on WSL2 g++-14 and 64.0 → 48.5 ns on Windows/MSVC, and
  `savina/bank-transaction` −29 % / −12 % (1c / 2c) on WSL2, 1c-park 232 -> 163 (-30 %), 1c-spin 229 -> 161 (-29 %), 2c-park 143 -> 109 (-24 %), 2c-spin 142 -> 106 (-25 %) on Windows. Do not constrain on the return
  type being exactly `task<E>`: a concept written that way silently selects a fallback.
- `answer` is the responder helper. It first calls `self.resolve_ask(e)` (routing any reply to one of
  the responder's own pending asks, or discarding an obsolete own response, returning early in both cases), then sets `e.response = fn(e)` and
  `reply()`s the same event back, preserving the correlation id (`request.h:488-495`). **`fn` must
  not throw** — a throwing handler terminates the worker core; carry failure in the response payload
  instead (`request.h:479-487`).
- `deadline` is an **absolute** completion time on the monotonic clock: `at_ns` counts `qb::mono_now()`'s nanoseconds (since 3.4, Huly
  QB-1199; it was a date, and a step of the time of day spent or extended the budget). Build it with `deadline_in(ctx, d)` or
  `deadline_at(when)`, never `at_ns` from a date: that lies decades ahead and never expires (a debug build asserts on an
  `at_ns` within ten years of the time of day; the "no deadline" spellings `deadline_in(ctx, duration::max())` and
  `deadline_at(mono_time::max())` pass). It is an instant of this boot: to hand a budget to another process or
  host, send what is left (`remaining`) and rebuild it there. Thread one `deadline` through a
  chain of `ask_by` calls to bound the *whole* chain end-to-end; each hop gets only the time the
  previous hop left (`request.h:375-384`, `:418-448`). `ask_by` throws `timeout_error` immediately,
  sending nothing, if the budget is already spent (`request.h:442-447`).

The asker routes replies by calling `resolve_ask(e)` in its own `on(E&)` handler
(`qb/src/qb/core/Actor.h:1603-1626`); one actor can both ask and answer the same event type
because `answer`/`resolve_ask` disambiguate replies from inbound requests
(`qb/tests/core/system/coroutine/ask-patterns.cpp:22-23`).

A true resolver result means **consumed**, not necessarily delivered: replies after completion,
timeout or cancellation are discarded without re-entering the user request function. This remains
true after the registry entry is reused: an entry stays with its owner's actor slot and records
the exact incarnation (the complete 64-bit `ActorId`) that last held it, and a reply addressed to a
dead incarnation never reaches the slot's next one. The registry retains the sum of the slots'
high-water demands and lazily allocated slot queues; when a generation is exhausted the entry is
retired instead of wrapping and also remains allocated. The 22-bit slot domain permits 4,194,304
retained entries per worker thread. The ask past them throws `std::bad_alloc` at its `co_await`; the
bound is on cumulative per-slot demand and retired generations, not just live asks.
An already-ended self
exchange is also discarded if its original request first arrives late.

An actor may also ask **itself** — `qb::ask(ctx, id(), ...)`, or an `ask_all` / `ask_any` whose targets include
it (Huly QB-1100). Its request and its reply then carry the same correlation id to the same actor, so their order
tells them apart while the exchange is live: the first arrival is the request and reaches the handler — also when the handler calls
`resolve_ask` before `answer` calls it again — and the next one is the answer, whatever its form: `reply()`,
`push_reply()`, a copy of the request, a freshly built event, or the answer of an actor the request was forwarded
to (see `ask_self_arrival` in `qb/src/qb/core/Actor.cpp:622-641`). The plain ask pays one compare for it at send time. Not from `onInit()`:
a self-ask before `onInit()` completes could never be answered — the handlers run only afterwards — and throws
`std::logic_error` at once (`qb/tests/core/system/coroutine/ask-self.cpp`).

### Example — typed round-trip

```cpp
// Exchange: request carries `seq`, the Request<int> base carries `response`.
struct Ping : public qb::Request<int> {
    int seq{0};
    Ping() = default;
    explicit Ping(int s) : seq(s) {}
};

// Responder — answers synchronously: response == seq * 2.
class Echoer : public qb::Actor {
public:
    qb::io::async::task<bool> onInit() override {
        registerEvent<Ping>(*this);
        co_return true;
    }
    void on(Ping &p) {
        qb::answer(*this, p, [](Ping const &r) { return r.seq * 2; });
    }
};

// Asker — inside a spawned coroutine.
spawn([mkt](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
    auto q = co_await qb::ask(ctx, mkt, Ping{21}, 500ms);
    g_typed_resp = q.response;             // 21 * 2 == 42
    ctx.push<PatternsDone>();
});
```
<!-- src: qb/tests/core/shared/AskResponders.h:58-77 (Ping, Echoer); qb/tests/core/system/coroutine/ask-patterns.cpp:176-180 (asker) -->

### Example — absolute deadline across a chain

```cpp
spawn([fast](qb::ScopedCoroContext c) -> qb::io::async::task<void> {
    const auto dl = qb::deadline_in(c, 100ms);            // whole budget
    // remaining(dl, c) reads back exactly 100'000'000 ns in the same loop pass. Zero there is a SPENT budget, and no limit to a call that
    // takes a timeout: test it before you pass it on, as ask_by does.

    try {                                                  // already-spent budget → fail fast
        (void) co_await qb::ask_by(c, fast, Probe{5}, qb::deadline{0});
    } catch (const qb::io::async::timeout_error &) { /* no request was sent */ }

    auto r = co_await qb::ask_by(c, fast, Probe{5}, qb::deadline_in(c, 500ms));
    use(r.response);                                       // seq 5 + 1 == 6
});
```
<!-- src: qb/tests/core/system/patterns/request-deadline.cpp:63-82 -->

### Flow — `ask` → `answer` correlation

```mermaid
sequenceDiagram
    participant Co as Asker coroutine
    participant Ctx as ScopedCoroContext
    participant Reg as Per-core continuation registry
    participant R as Responder actor
    participant H as Asker on(E&)

    Co->>Ctx: co_await qb::ask(ctx, target, req, timeout)
    Note over Ctx: ask_take() → req.correlation_id
    Ctx->>R: push_to<E>(target, req)
    Note over Co: suspend on ask_awaiter (arms a request deadline in the core's clock, no watcher)
    R->>R: on(E&) → qb::answer(*this, e, fn)
    Note over R: resolve_ask(e) is false (not our ask)<br/>e.response = fn(e)
    R->>H: reply(e)  (swaps src/dest, keeps correlation_id)
    H->>Reg: resolve_ask(e) matches correlation_id
    Reg-->>Co: resume → returns filled E
    Note over Co: timeout → timeout_error · kill → cancelled_error
```
<!-- Reflects qb/src/qb/core/patterns/request.h:335-339,488-495 and qb/src/qb/core/Actor.h:1603-1626 -->

---

## Scatter-gather (`scatter.h`)

**Solves:** fan one request out to many actors and gather replies — all of them, the first, the
first `k`, or all under a concurrency cap.

### Public API

| Symbol | Signature | Source |
|---|---|---|
| `qb::ask_all` (all) | `task<std::vector<E>> ask_all(ScopedCoroContext, std::vector<ActorId> targets, E req, qb::duration timeout)` | `scatter.h:57-66` |
| `qb::ask_all` (bounded) | `task<std::vector<E>> ask_all(…, qb::duration timeout, std::size_t max_in_flight)` | `scatter.h:111-123` |
| `qb::ask_any` | `task<E> ask_any(ScopedCoroContext, std::vector<ActorId> targets, E req, qb::duration timeout)` | `scatter.h:141-151` |
| `qb::ask_quorum` | `task<std::vector<E>> ask_quorum(ScopedCoroContext, std::vector<ActorId> targets, std::size_t k, E req, qb::duration timeout)` | `scatter.h:290-314` |

- **`ask_all`** asks every target with a copy of `req` and awaits **all** replies, returned in input
  order; built on `when_all`. Throws `timeout_error` if **any** target fails to reply in time
  (`scatter.h:38-66`).
- **Bounded `ask_all`** caps concurrency at `max_in_flight` via a shared cancellation-aware
  `qb::io::async::semaphore` — a true sliding window (a new ask starts the instant one finishes).
  `max_in_flight == 0` (or `>= targets.size()`) is equivalent to the unbounded overload
  (`scatter.h:88-123`).
- **`ask_any`** races all targets and resolves with the **first** reply; losers are reclaimed
  immediately (their ask timers stopped) rather than lingering. Built on `when_any`
  (`scatter.h:125-151`).
- **`ask_quorum`** asks every target and resolves with the **first `k`** successful replies, in
  completion order (`k` clamped to `[1, targets.size()]`; empty vector if `k == 0` or no targets).
  Throws the first failure of a target, as it is — a `timeout_error` for one that did not answer — once
  the quorum is provably unreachable, i.e. `fail > total - need` (`scatter.h:267-314`). Surplus replies beyond `k` are
  dropped (`scatter.h:281-284`). Internally it spawns one detached collector per target into a
  shared `quorum_state`; the awaiter's destructor clears `st->cont` so a late collector cannot
  resume a reclaimed frame (`scatter.h:153-263`).

### Example — bounded scatter (`ask_all` with a cap)

```cpp
spawn([targets, cap](qb::ScopedCoroContext c) -> qb::io::async::task<void> {
    std::vector<Probe> r;
    if (cap == 0)
        r = co_await qb::ask_all(c, targets, Probe{10}, 2s);       // unbounded
    else
        r = co_await qb::ask_all(c, targets, Probe{10}, 2s, cap);  // ≤ cap in flight
    int s = 0;
    for (auto const &e : r) s += e.response;                       // N * (10+1)
    g_sum.store(s);
    qb::Main::stop();
});
```
<!-- src: qb/tests/core/system/patterns/aggregate-scatter.cpp:105-117 -->

### Example — quorum (first `k` of `n`)

```cpp
spawn([targets, k, to](qb::ScopedCoroContext c) -> qb::io::async::task<void> {
    try {
        auto r = co_await qb::ask_quorum(c, targets, k, Probe{10}, to);
        // r.size() == k, in completion order; each response == seq(10)+1.
    } catch (const qb::io::async::timeout_error &) {
        // quorum became unreachable (too many silent/failed targets)
    } catch (const qb::io::async::cancelled_error &) {
        // the asker was killed while parked
    }
});
```
<!-- src: qb/tests/core/system/patterns/aggregate-quorum.cpp:92-108 -->

### Flow — `ask_all` bounded sliding window

```mermaid
sequenceDiagram
    participant Co as ask_all coroutine
    participant Sem as semaphore(max_in_flight)
    participant T1 as target[0]
    participant T2 as target[1]
    participant Tn as target[n-1]

    Note over Co: launch one gated_ask per target (all at once)
    Co->>Sem: gated_ask[0] acquire (token-aware) → granted
    Co->>Sem: gated_ask[1] acquire → granted
    Co->>Sem: gated_ask[n-1] acquire → BLOCKED (cap reached)
    Co->>T1: ask copy of req
    Co->>T2: ask copy of req
    T1-->>Co: reply → release_guard frees a permit
    Sem-->>Co: gated_ask[n-1] resumes → ask target[n-1]
    Tn-->>Co: reply
    T2-->>Co: reply
    Note over Co: when_all resolves → vector<E> in input order
    Note over Co: any timeout → timeout_error · kill → cancelled_error (no permit leak)
```
<!-- Reflects qb/src/qb/core/patterns/scatter.h:68-123 -->

---

## Discovery and liveness (`discovery.h`)

**Solves:** an awaitable replacement for the legacy fire-and-forget
`require<T>()` + `on(RequireEvent&)` + `is<T>()` dance — probe one actor, or discover all live actors
of a type within a time window.

### Public API

| Symbol | Signature | Source |
|---|---|---|
| `qb::ping` | `task<bool> ping(ScopedCoroContext ctx, ActorId target, qb::duration timeout = std::chrono::seconds{1})` | `discovery.h:191-201` |
| `qb::require<_Actor>` | `task<std::vector<ActorId>> require(ScopedCoroContext ctx, qb::duration timeout = std::chrono::milliseconds{200})` | `discovery.h:222-239` |

- **`ping`** sends a wildcard `PingEvent` (`type == 0`); any live actor replies. Returns `true` if
  `target` replied within `timeout`, else `false` (`discovery.h:178-201`).
- **`require<_Actor>`** broadcasts a typed `PingEvent` to every core and collects the `RequireEvent`
  replies for the whole window, returning the responders' ids (empty if none)
  (`discovery.h:203-239`).
- Replies are routed automatically by `Actor`'s default `on(RequireEvent&)` (which calls
  `resolve_require`) — **no handler boilerplate** (`qb/src/qb/core/Actor.h:682-697`). Both work
  inside `onInit()` because replies reach an *Activating* asker through the continuation registry
  (`discovery.h:187-189`, `:212-216`). Throws `cancelled_error` on kill; never throws on timeout
  (a timed-out `ping` returns `false`, a timed-out `require` returns the partial set)
  (`discovery.h:136-148`). An obsolete own discovery reply is consumed without invoking the
  legacy unsolicited handler; true from `resolve_require` does not imply a coroutine resumed.

### Example

```cpp
spawn([target](qb::ScopedCoroContext c) -> qb::io::async::task<void> {
    bool alive = co_await qb::ping(c, target, 150ms);             // targeted liveness
    bool dead  = co_await qb::ping(c, qb::ActorId{}, 100ms);      // invalid id → false (timeout)
    auto found = co_await qb::require<DiscWorker>(c, 120ms);      // discover all live DiscWorkers
    use(found.size());
});
```
<!-- src: qb/tests/core/system/patterns/discovery-ping-require.cpp:82-90 -->

A plain actor answers discovery out of the box — the kernel auto-registers `PingEvent`, so a worker
needs no special handler to be discoverable
(`qb/tests/core/system/patterns/discovery-ping-require.cpp:54-61`).

---

## Saga orchestration (`saga.h`)

**Solves:** a sequence of steps where each step can register a compensating action; if a later step
fails, the registered compensations run in reverse order before the failure propagates.

### Public API

| Symbol | Signature | Source |
|---|---|---|
| `qb::SagaScope` | `class SagaScope { void on_compensate(Comp&&); std::size_t pending() const; task<void> compensate(); }` | `saga.h:45-118` |
| `qb::run_saga` | `task<void> run_saga(ScopedCoroContext ctx, Body body)` | `saga.h:145-172` |

- `run_saga` runs `body(ctx, saga)`. On success it returns with nothing to compensate. On a
  **non-cancellation** failure it captures the exception, runs the registered compensations in LIFO
  order, as `saga.compensate()` does, then re-throws the original failure (`saga.h:147-172`).
- A **`cancelled_error`** (the actor is being killed) is re-thrown **without** compensation — abort
  hard (`saga.h:153-154`).
- `compensate()` is best-effort: an exception thrown by one compensation is contained -- logged at WARN with its `what()` since 3.4 -- so the rest
  still run; but if a compensation throws `cancelled_error` (kill mid-rollback) the remaining
  compensations are skipped (`saga.h:69-95`). A compensation is any callable returning
  `task<void>` — typically another `qb::ask(...)` (`saga.h:39-44`).

### Example

```cpp
co_await qb::run_saga(ctx, [ok, silent](qb::ScopedCoroContext c, qb::SagaScope &saga)
                           -> qb::io::async::task<void> {
    (void) co_await qb::ask(c, ok, SagaQ{1}, 500ms);              // step 1
    saga.on_compensate([c, ok]() -> qb::io::async::task<void> {
        (void) co_await qb::ask(c, ok, SagaQ{2}, 500ms);          // undo step 1 (runs LAST)
    });
    (void) co_await qb::ask(c, ok, SagaQ{3}, 500ms);              // step 2
    saga.on_compensate([c, silent]() -> qb::io::async::task<void> {
        (void) co_await qb::ask(c, silent, SagaQ{4}, 1000ms);     // undo step 2 (runs FIRST)
    });
    (void) co_await qb::ask(c, silent, SagaQ{5}, 30ms);           // step 3 TIMES OUT → rollback
});
```
<!-- src: qb/tests/core/system/patterns/saga-cancel.cpp:123-141 -->

---

## Resilience (`resilience.h`)

**Solves:** make a call survive transient failures — retry with backoff, fail fast through a circuit
breaker, throttle with a token bucket, and isolate with a concurrency bulkhead.

### Public API

| Symbol | Signature | Source |
|---|---|---|
| `qb::retry_policy` | `struct { int max_attempts=3; qb::duration backoff=50ms; double multiplier=2.0; qb::duration max_backoff=1s; double jitter=0.0; }` | `resilience.h:46-60` |
| `qb::ask_retry` | `task<E> ask_retry(ScopedCoroContext, ActorId target, E req, qb::duration timeout, qb::retry_policy policy = {})` | `resilience.h:466-486` |
| `qb::CircuitBreaker` | `class { enum class State{closed,open,half_open}; CircuitBreaker(unsigned failure_threshold, qb::duration cooldown); bool allow(uint64_t now_ns); void on_success(); void on_failure(uint64_t); void on_abandoned(uint64_t); void on_abandoned(uint64_t now_ns, std::uint32_t trial); std::uint32_t trial() const; State state() const; unsigned failure_count() const; }` | `resilience.h:125-257` |
| `qb::circuit_open_error` | `struct circuit_open_error : std::runtime_error` | `resilience.h:103-106` |
| `qb::ask_guarded` | `task<E> ask_guarded(ScopedCoroContext, std::shared_ptr<CircuitBreaker> breaker, ActorId target, E req, qb::duration timeout)` | `resilience.h:558-585` |
| `qb::rate_limiter` | `class { rate_limiter(double capacity, qb::duration per_token); bool try_acquire(uint64_t now_ns); task<void> acquire(ScopedCoroContext); double tokens(uint64_t now_ns); }` | `resilience.h:280-347` |
| `qb::bulkhead` | `class { explicit bulkhead(std::size_t max_concurrent); class slot; task<slot> enter(ScopedCoroContext); bool try_enter(slot&); std::size_t available() const; }` | `resilience.h:372-445` |

- **`ask_retry`** retries only `timeout_error` (a kill propagates at once). The wait before retry `n`
  is `min(backoff * multiplier^(n-1), max_backoff)`, computed overflow-safely; backoff waits are
  cancellation-aware (`ctx.sleep`). Throws `timeout_error` after `max_attempts` tries
  (`resilience.h:38-60`, `:447-486`). `jitter` in `[0,1]` draws the actual wait uniformly from
  `[backoff*(1-jitter), backoff]` to desynchronize retry storms (`resilience.h:51-59`).
- **`CircuitBreaker`** is a timer-less single-thread state machine the caller drives with readings of a
  monotonic clock, the same one for every call: `breaker.allow(qb::mono_now())`, or the same in nanoseconds (the forms
  that take a `qb::mono_time`: since 3.4, Huly QB-1420). `ask_guarded` reads `qb::mono_now()` (since 3.4,
  Huly QB-1199; on `ctx.time()` a step of the time of day skipped the cooldown, a step back by unsigned wrap); a reading
  older than the one its cooldown runs from counts as no time elapsed (since 3.4, Huly QB-1237: it wrapped too), and a
  stamp older than that start leaves it in place, a trial's admission being the start too (since 3.4, Huly QB-1264: it moved the start back). It trips **open** after `failure_threshold` consecutive failures, fails fast during
  `cooldown`, then admits exactly **one** half-open trial; a success closes it, a failure re-opens it
  (`resilience.h:108-169`). `on_abandoned` releases a half-open trial that ended without a verdict so
  the breaker is not wedged (`resilience.h:191-205`). Every half-open admission is numbered
  (`trial()`), and `on_abandoned(now, trial)` releases only the trial it names, if it is still the
  one in flight — the form for a caller that may not hold it: a call admitted while closed, or a
  trial already superseded (`resilience.h:207-236`). Hold it by `std::shared_ptr` so a coroutine can
  capture it by value and outlive its actor (`resilience.h:116-119`).
- **`ask_guarded`** fails fast with `circuit_open_error` (sending nothing) when the breaker is open;
  otherwise it records the outcome — success closes the breaker, a timeout/other error is a failure
  that may trip it, and a kill is **not** counted as a failure. The call `allow()` admitted as the
  half-open trial owns it until its verdict: killed, or its frame destroyed while parked (a `when_any`
  / race loser, a `with_deadline` expiry, a torn-down scope), it releases its own trial and the
  cooldown is re-armed; a call admitted while closed releases nothing (`resilience.h:535-585`, the
  lease `:499-532`; Huly QB-297).
- **`rate_limiter`** is a token bucket: starts full with `capacity` tokens, regenerates one every
  `per_token`. `acquire(ctx)` waits (cancellation-aware) when empty; `try_acquire(qb::mono_now())` is the
  non-blocking probe (`resilience.h:262-347`). Both run on a monotonic clock: `acquire(ctx)` reads `qb::mono_now()`
  (since 3.4, Huly QB-1199; on `ctx.time()` a step back stopped the refill until the time of day caught up).
- **`bulkhead`** caps concurrent operations. `enter(ctx)` returns an RAII `slot` that frees the
  permit on scope exit, waiting (cancellation-aware) when full; `try_enter` is non-blocking. Built on
  the cancel-aware `semaphore`, so a killed actor parked on a full bulkhead unwinds without leaking a
  slot (`resilience.h:352-445`).

### Example — retry, and a breaker-guarded ask

```cpp
// Retry with backoff (capture by value).
spawn([t, attempts](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
    try {
        auto r = co_await qb::ask_retry(ctx, t, Ping{7}, kAskTimeout, make_policy(attempts));
        use(r.response);
    } catch (const qb::io::async::timeout_error &) { /* all attempts exhausted */ }
});

// Circuit-breaker-guarded ask — the breaker is shared by shared_ptr and captured by value.
auto breaker = std::make_shared<qb::CircuitBreaker>(2u, 10s);   // opens after 2 failures
spawn([b = breaker, t, n](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
    for (int i = 0; i < n; ++i) {
        try {
            auto r = co_await qb::ask_guarded(ctx, b, t, Ping{i}, kAskTimeout);
            (void) r;
        } catch (const qb::circuit_open_error &)        { /* failed fast, no request sent */ }
        catch (const qb::io::async::timeout_error &)    { /* counted as a breaker failure */ }
    }
});
```
<!-- src: qb/tests/core/system/coroutine/coroutine-resilience.cpp:158-169 (ask_retry); qb/tests/core/system/coroutine/coroutine-resilience.cpp:432-452,481 (ask_guarded) -->

### Example — rate limiter and bulkhead

```cpp
// Throttle: burst 2, then 1 token / 15ms — all four acquires complete (throttled, not dropped).
spawn([](qb::ScopedCoroContext c) -> qb::io::async::task<void> {
    auto rl = std::make_shared<qb::rate_limiter>(2.0, 15ms);
    for (int i = 0; i < 4; ++i) {
        co_await rl->acquire(c);                 // first 2 immediate, next 2 wait
        do_work();
    }
});

// Bulkhead: at most 2 concurrent ops; the slot frees on scope exit.
auto bh = std::make_shared<qb::bulkhead>(2);
spawn([bh](qb::ScopedCoroContext c) -> qb::io::async::task<void> {
    auto slot = co_await bh->enter(c);           // waits while 2 are already in flight
    co_await c.sleep(15ms);
});                                              // slot released here
```
<!-- src: qb/tests/core/system/patterns/resilience-rate-limiter.cpp:57-67; qb/tests/core/system/patterns/resilience-bulkhead.cpp:64-74 -->

---

## Streaming (`streaming.h`)

**Solves:** a request that yields **many** replies — the responder pushes chunks for one request and
the asker drains them one at a time until end-of-stream.

### Public API

| Symbol | Signature | Source |
|---|---|---|
| `qb::StreamRequest<Chunk>` | `struct StreamRequest : qb::AskEvent { using chunk_type = Chunk; Chunk chunk{}; bool stream_done = false; }` | `streaming.h:60-65` |
| `qb::stream<E>` | `class { stream(uint64_t, shared_ptr<…>, qb::duration); stream_next_awaiter<E> next(); }` (move-only) | `streaming.h:268-307` |
| `qb::stream_overflow_error` | `struct stream_overflow_error : std::runtime_error` | `streaming.h:91-94` |
| `qb::ask_stream` | `stream<E> ask_stream(ScopedCoroContext, ActorId target, E req, qb::duration timeout = std::chrono::seconds{5}, std::size_t capacity = 256)` | `streaming.h:331-357` |
| `qb::yield_answer` | `void yield_answer(Actor &self, E const &request, typename E::chunk_type chunk)` | `streaming.h:367-374` |
| `qb::end_stream` | `void end_stream(Actor &self, E const &request)` | `streaming.h:383-389` |

- `ask_stream` sends the request (its `correlation_id` is the stream id) and returns a `stream<E>`.
  Drain it with `while (auto c = co_await s.next()) use(c->chunk);` — `next()` yields each chunk in
  FIFO order, then `std::nullopt` at end-of-stream (`streaming.h:309-357`).
- The responder pushes chunks with `yield_answer(self, request, chunk)` and signals completion with
  `end_stream(self, request)` (`streaming.h:359-389`). Chunks are `AskEvent`s, so the asker routes
  them via `resolve_ask(e)` in its `on(E&)` (`streaming.h:323-329`). Live chunks enter the stream
  buffer and waiter wakeups may be queued; obsolete own chunks are consumed without waking anyone.
- `next()` throws `timeout_error` if no chunk arrives within the **per-chunk** timeout,
  `cancelled_error` on kill, and `stream_overflow_error` if the responder outran the buffer (a loud
  failure, not a silent drop) (`streaming.h:290-301`, `:126-137`). Works inside `onInit()`
  (`streaming.h:323-324`).

### Example

```cpp
struct Feed : qb::StreamRequest<int> { int count{0}; };

// Producer — emits `count` chunks then ends the stream.
void on(Feed &e) {
    for (int i = 0; i < e.count; ++i)
        qb::yield_answer(*this, e, i * 10);     // chunks 0,10,20,…
    qb::end_stream(*this, e);
}

// Consumer — drains chunks one at a time.
spawn([prod, count, to](qb::ScopedCoroContext c) -> qb::io::async::task<void> {
    Feed f; f.count = count;
    auto s = qb::ask_stream(c, prod, f, to);
    try {
        while (auto chunk = co_await s.next())
            sum += chunk->chunk;                // 0+10+20+30+40 == 100
    } catch (const qb::io::async::timeout_error &) { /* no end marker in time */ }
      catch (const qb::io::async::cancelled_error &) { /* killed while parked */ }
});
```
<!-- src: qb/tests/core/system/patterns/streaming-ask-stream.cpp:53-120 -->

---

## Pub/sub (`pubsub.h`)

**Solves:** a per-core publish/subscribe bus for one topic event type — no coroutine required.

### Public API

| Symbol | Signature | Source |
|---|---|---|
| `qb::PubSub<Topic>` | `class PubSub : public qb::ServiceActor<PubSub<Topic>>` | `pubsub.h:267-268` |
| `PubSub::subscribe` | `bool subscribe(ActorId who)` (idempotent; `true` when the next publication reaches `who`) | `pubsub.h:277-297` |
| `PubSub::unsubscribe` | `void unsubscribe(ActorId who)` | `pubsub.h:298-302` |
| `PubSub::publish` | `template <class... Args> void publish(Args const &...args)` | `pubsub.h:324-346` |
| `PubSub::subscriber_count` | `std::size_t subscriber_count() const noexcept` | `pubsub.h:316-322` |

`PubSub<Topic>` is a `ServiceActor` (one instance per `VirtualCore`); add it with
`main.addActor<qb::PubSub<Topic>>(coreId)`. Same-core actors reach it via
`getService<qb::PubSub<Topic>>()`. A subscriber calls `subscribe(id())` (and registers a `Topic`
handler); a publisher calls `publish(args…)`, which builds a `Topic{args…}` and pushes a copy to
every current subscriber. **Per-core by design** — a publication reaches subscribers on the bus's own
core only; add a bus per core for cross-core topics (`pubsub.h:224-228`).

`subscribe()` and `unsubscribe()` find the subscriber by its id, O(1) amortized whatever their number. A
subscriber that dies without `unsubscribe()` stays in the list until the next sweep -- a `subscribe()` that
finds the list doubled since the last one, or every 1 024th publication (since 3.4, Huly QB-1284; 3.3 swept at
every subscribe) --, and each publication meanwhile pushes to it a `Topic` the core reports as a `not_found`
dead letter (to its hook and its counter each time; in its log for the first 16, then at each power of two; a
publication that reaches a subscriber killed earlier in the same pass, before its removal, is reported by
nothing): `unsubscribe()` before dying is what leaves nothing behind. A sweep keeps every live actor of this
core, one whose `onInit()` still runs included, whatever it adds there, and `subscriber_count()` counts it (since
3.4; 3.3 dropped it at the next subscribe). What is published to such a subscriber waits for it: the core holds up to
`VirtualCore::kActivationStashCap` events for an Activating actor and delivers them in order once its `onInit()`
completes; the next one fails the activation. Subscribe once `onInit()`'s awaits are done, unless what is
published meanwhile is wanted on activation and fits that bound. The list holds at most twice what the last
sweep kept, plus one. `subscribe()` returns `true` when the next publication reaches the subscriber, now or once
its `onInit()` completes, and refuses, returning `false`, an id of another core, a broadcast or an invalid one, and
an actor that is dead, killed or whose activation has failed (since 3.4; 3.3 added it, and the next sweep dropped it). A
publication walks the subscribers in the order they subscribed, whatever was removed (`pubsub.h:35-215`).

### Example

```cpp
// Subscriber onInit (same core as the bus):
registerEvent<Tick>(*this);
getService<qb::PubSub<Tick>>()->subscribe(id());

// Publisher (same core):
auto *bus = getService<qb::PubSub<Tick>>();
for (int i = 1; i <= publications; ++i)
    bus->publish(i);                            // builds Tick{i}, fans out to all subscribers

// Wiring (the bus is added first):
main.addActor<qb::PubSub<Tick>>(0);
```
<!-- src: qb/tests/core/system/patterns/pubsub-fanout.cpp:126-127,192-194,208 -->

---

## Supervision (`supervisor.h`)

**Solves:** restart child actors when they terminate — on their own report, or, in watch mode,
whatever ended them — with selectable restart strategies and an optional restart-intensity cap — no
coroutine required.

### Public API

| Symbol | Signature | Source |
|---|---|---|
| `qb::restart_strategy` | `enum class { one_for_one, one_for_all, rest_for_one }` | `supervisor.h:45-49` |
| `qb::supervision` | `enum class { cooperative, watch }` | `supervisor.h:56-60` |
| `qb::ChildDown` | `struct ChildDown : qb::Event { std::size_t slot; std::uint64_t generation; ChildDown(std::size_t,std::uint64_t); }` | `supervisor.h:69-75` |
| `qb::SupervisedActor` | `class SupervisedActor : public qb::Actor { SupervisedActor(ActorId,std::size_t,std::uint64_t); ActorId supervisor() const; void notify_supervisor_down() const; void stop(); }` | `supervisor.h:88-117` |
| `qb::Supervisor` | `class Supervisor : public qb::Actor` | `supervisor.h:147-359` |
| `Supervisor` ctor | `Supervisor(restart_strategy, std::size_t child_count, unsigned max_restarts = 0, qb::duration restart_window = qb::duration::zero(), qb::supervision mode = qb::supervision::cooperative)` | `supervisor.h:159-165` |
| `Supervisor::spawn_child` | `virtual ActorId spawn_child(std::size_t slot, std::uint64_t generation) = 0` | `supervisor.h:258-263` |
| `Supervisor::on_escalate` | `virtual void on_escalate()` (default no-op) | `supervisor.h:265-267` |
| `Supervisor::child` / `restarts` / `restarts_in_window` / `child_count` | `ActorId child(std::size_t) const · unsigned restarts() const · std::size_t restarts_in_window() const · std::size_t child_count() const` | `supervisor.h:221-255` |

- Override `spawn_child(slot, generation)` to create child `slot` with
  `addRefActor<Child>(id(), slot, generation, …)` where `Child` derives from `SupervisedActor`. A
  child calls `stop()` to terminate cooperatively (it sends `ChildDown`, then `kill()`s itself); the
  supervisor restarts it per the strategy, bumping each restarted slot's **generation** so stale
  `ChildDown`s are ignored (`supervisor.h:122-147`, `:182-187`, `:271-297`).
- `one_for_one` restarts only the dead child; `one_for_all` restarts every child; `rest_for_one`
  restarts the dead child and every child started after it (`supervisor.h:45-49`, `:285-296`).
- `max_restarts` (0 = unlimited) caps restart intensity and calls `on_escalate()` past the cap —
  cumulative, or, with a non-zero `restart_window`, as a sliding-window "N restarts within T" rule
  (`supervisor.h:122-147`, `:314-336`). A slot given up on holds no child from then on (`child(slot)`
  is invalid): its allocation slot can be reused with a new instance ID. The supervisor clears
  its child record, so its teardown does not retain a retired child (`supervisor.h:273-284`).
  `restarts()` counts every restart since the start;
  `restarts_in_window()` counts those the window cap still sees, the number compared with
  `max_restarts`: how close the next failure is to escalating. It is 0 with no window, and 0 with no
  cap: an uncapped supervisor records no restart time, so its history cannot grow (3.3, Huly QB-299;
  `supervisor.h:231-250`, `:328-336`).
- Killing the supervisor tears down its children first (sending each a `KillEvent`, then `kill()`ing
  itself), so children are never orphaned; `Main::stop()` / `SIGINT` already broadcast to every actor
  (`supervisor.h:204-219`).
- **Cooperative by default:** a child that dies *without* calling `stop()` (e.g. a failed `onInit`) is
  not auto-detected — supervision keys off the `ChildDown` notification (`supervisor.h:136-146`). Its id
  can remain recorded in that supervision slot. Its stale instance ID cannot target a replacement,
  but the supervisor still needs watch mode to learn that the child is gone and restart it.
- **Watch mode** (since 3.3): with `qb::supervision::watch` as the constructor's last argument the
  supervisor also watches every child it spawns (`qb::Actor::watch`, Huly QB-51) and restarts one gone
  for any reason on its `qb::DownEvent` — a `kill()` from elsewhere, a failed or throwing `onInit()`; a
  child whose `onInit()` fails synchronously (`spawn_child` returns an invalid id) is restarted on the
  next pass, never recursively. A child that calls `stop()` is still restarted once: the supervisor
  unwatches a child before it replaces it, so the death of the outgoing child is never taken for its
  replacement's, even if the same actor slot is reused with a new generation (`supervisor.h:189-202`, `:299-312`). Pair the mode
  with `max_restarts`: a child that always fails would otherwise be restarted forever.

### Example

```cpp
class TestWorker : public qb::SupervisedActor {
    qb::ActorId _coord;
    std::size_t _slot;
public:
    TestWorker(qb::ActorId sup, std::size_t slot, std::uint64_t gen, qb::ActorId coord)
        : qb::SupervisedActor(sup, slot, gen), _coord(coord), _slot(slot) {}
    qb::io::async::task<bool> onInit() override {
        registerEvent<Crash>(*this);
        push<SpawnAck>(_coord, _slot, id(), supervisor());
        co_return true;
    }
    void on(Crash &) { stop(); }                // notify supervisor + kill → triggers a restart
};

class TestSupervisor : public qb::Supervisor {
    qb::ActorId _coord;
public:
    TestSupervisor(qb::restart_strategy strat, std::size_t count, qb::ActorId coord)
        : qb::Supervisor(strat, count), _coord(coord) {}
    qb::io::async::task<bool> onInit() override {
        registerEvent<TriggerCrash>(*this);
        co_return co_await qb::Supervisor::onInit();   // registers ChildDown + spawns children
    }
protected:
    qb::ActorId spawn_child(std::size_t slot, std::uint64_t generation) override {
        return addRefActor<TestWorker>(id(), slot, generation, _coord).id();
    }
};
```
<!-- src: qb/tests/core/system/patterns/supervisor-strategies.cpp:199-252 -->

A subclass that overrides `onInit()` must `co_await qb::Supervisor::onInit()` — the base registers
`ChildDown` and `KillEvent` (and `qb::DownEvent` in watch mode) and spawns the initial children
(`qb/src/qb/core/patterns/supervisor.h:167-180`,
`qb/tests/core/system/patterns/supervisor-strategies.cpp:233-237`).

---

## Routing (`routing.h`)

**Solves:** distribute work across a pool of worker actors — round-robin or sticky-by-key — with a
small, allocation-light helper. No coroutine required.

### Public API

| Symbol | Signature | Source |
|---|---|---|
| `qb::WorkerPool` | `class { WorkerPool(); explicit WorkerPool(std::vector<ActorId>); void add(ActorId); void remove(ActorId); bool empty() const; std::size_t size() const; const std::vector<ActorId>& workers() const; ActorId next(); ActorId for_key(std::uint64_t) const; }` | `routing.h:48-102` |

`WorkerPool` holds a list of worker `ActorId`s and a round-robin cursor. The actor picks a worker and
`push`es to it: `pool.next()` (round-robin), `pool.for_key(k)` (sticky — the same key always maps to
the same worker until the pool size changes), or iterate `workers()` to broadcast. It does **not**
own the workers or track liveness — pair it with discovery/supervision if workers come and go.
`remove(id)` drops every occurrence of `id` (an id added twice weighs twice in the round-robin) and
keeps the cursor an index of the pool, back to 0 once the pool is empty — before 3.3 a pool emptied by
one `remove()` with the cursor past 0 kept it, and the next refill's `next()` read past the end (Huly
QB-298; `routing.h:62-70`).
`next()` and `for_key()` require a non-empty pool (asserted) (`routing.h:33-101`).

### Example

```cpp
qb::WorkerPool pool{_workers};
for (int i = 0; i < kJobs; ++i)
    push<Job>(pool.next(), i);                   // 9 jobs / 3 workers → 3 each, in delivery order
// Sticky-by-key:
push<Session>(pool.for_key(userId), s);          // same user → same worker
```
<!-- src: qb/tests/core/system/patterns/routing-dispatch.cpp:139-142; qb/src/qb/core/patterns/routing.h:42-46 -->

---

## Idempotency (`idempotency.h`)

**Solves:** responder-side request de-duplication: a retried request is answered from a cache, its side effect not run
again.

### Public API

| Symbol | Signature | Source |
|---|---|---|
| `qb::idempotent_event` | `concept` — an `ask_event_type` that also has `e.response` and `e.idempotency_key` | `idempotency.h:51-55` |
| `qb::dedup_map<Key,Resp>` | `class { explicit dedup_map(std::size_t capacity = 1024); const Resp* find(const Key&); void put(const Key&, Resp); bool contains(const Key&) const; std::size_t size() const; std::size_t capacity() const; void clear(); }` | `idempotency.h:92-285` |
| `qb::dedup_reply_dies_quietly<Reply>` | `template <typename Reply> inline constexpr bool` — a program specialises it to `true` for its own reply | `idempotency.h:57-77` |
| `qb::answer_idempotent` | `void answer_idempotent(Actor &self, E &e, Cache &cache, Fn &&fn)` | `idempotency.h:315-336` |

Because `ask_retry` re-sends a request with a fresh correlation id per attempt, a reply lost to a
timeout would make the responder run its effect twice. Carry a **stable** `idempotency_key` on the
request (added to your `Request<Resp>` subtype) and let the responder de-duplicate by it
(`idempotency.h:1-9`, `:43-55`).

- `answer_idempotent` (1) consumes live or obsolete own responses via `resolve_ask(e)`, returning
  before cache lookup, effect or reply, (2) for a non-default key already in
  the cache, replies the cached response **without** running `fn`, otherwise (3) runs `fn`, caches
  the result, and replies. A default-valued key (`{}`) bypasses the cache — always runs `fn`. The promise lasts as long as
  the response is kept: `fn` runs again for a key evicted since -- give the cache room for the keys a client may still
  retry -- and for one whose response was not kept, something having thrown. An effect that must not happen twice records
  its key with itself, in one transaction
  (`idempotency.h:288-336`).
- `dedup_map` is a bounded **LRU** cache (`find` promotes to most-recently-used; inserting past
  `capacity` evicts the least-recently-used entry). Core-local, no locking — use it as a responder
  member (`idempotency.h:79-286`). Copies rebuild their index against their own LRU list, so source and copy can be changed independently. Copy assignment requires a hash index whose swap cannot throw; copy construction remains available with other copyable key types. A cached value dies with the map whole -- an evicted or a replaced one at the end of `put()`, the new value in; a cleared one, or one moved over or destroyed with the map, once nothing names it and the list has let its node go -- so a value whose destructor calls `find()` or `put()` meets a consistent map; what it puts while the map is cleared or destroyed goes too, and `clear()` allocates nothing (`idempotency.h:131-146`, `:167-192`, `:212-237`, `:248-273`).
- That promise costs a replacement and a `clear()` a few moves. A reply whose destructor calls nothing of the
  program's needs none of it: the map knows it of a trivially copyable type, of the standard strings and of vectors of
  such replies, with the standard allocator, and a program says it of its own aggregate of those, at namespace scope,
  before the first use of the map (`idempotency.h:57-77`):
  `template <> inline constexpr bool qb::dedup_reply_dies_quietly<Receipt> = true;`. Said of a reply whose destructor
  does call the map, it has it read a map half changed.

### Example

```cpp
struct Charge : qb::Request<int> { std::uint64_t idempotency_key{0}; int amount{0}; };

class IdemBank : public qb::Actor {
    qb::dedup_map<std::uint64_t, int> _seen{16};
public:
    qb::io::async::task<bool> onInit() override { registerEvent<Charge>(*this); co_return true; }
    void on(Charge &e) {
        qb::answer_idempotent(*this, e, _seen, [](Charge const &r) {
            return r.amount * 10;                // the side effect — not run again while the key is cached
        });
    }
};
```
<!-- src: qb/tests/core/system/patterns/idempotency-answer.cpp:50-74 -->

---

## Aggregation (`aggregate.h`)

**Solves:** coalesce a stream of small items into batches, flushed on a count or time trigger, to
amortize a costly per-item action.

### Public API

| Symbol | Signature | Source |
|---|---|---|
| `qb::batcher<T>` | `class { batcher(std::size_t max, qb::duration window, std::function<void(std::vector<T>&&)> on_flush); void add(ScopedCoroContext ctx, T item); void flush(); std::size_t pending() const; }` | `aggregate.h:66-156` |

`batcher` flushes the whole buffered vector (running `on_flush(std::vector<T>&&)` once) as soon as
either `max` items are buffered or `window` has elapsed since the first item of the batch was added — whichever
comes first (`window <= 0` ⇒ size-only, no timer). The window timer is a cancellation-aware coroutine
bound to the actor scope (`ctx`), so a killed actor **drops** the pending flush (buffered items are
not flushed — call `flush()` from a shutdown handler to drain). An `add()` that throws, for want of
memory, has buffered nothing; what `on_flush` throws comes after the batch was handed over. Core-local, no locking
(`aggregate.h:41-125`).

Hold it as an **actor member**. Unlike the resilience helpers (captured by value into a coroutine), a
`batcher` is used synchronously from handlers and `on_flush` **may safely reference the actor**
(`[this]`): the scope-bound timer guarantees the flush never fires after the actor is gone
(`aggregate.h:54-64`). It may also end its own batcher -- one per key, erased as it flushes: what it captured lasts until
it has returned.

### Example

```cpp
class BatchCountActor : public qb::Actor {
    qb::batcher<int> _batch{3, 5s, [](std::vector<int> &&b) { db_write(std::move(b)); }};
public:
    qb::io::async::task<bool> onInit() override {
        for (int i = 0; i < 7; ++i)
            _batch.add(context(), i);            // flushes synchronously at 3 and at 6
        // pending() == 1 here (item #7 buffered; the 5s window has not fired)
        co_return true;
    }
};
```
<!-- src: qb/tests/core/system/patterns/aggregate-batcher.cpp:88-103 -->

---

## Run-time creation on another core (`spawn.h`)

**Solves:** create an actor on a chosen core **while the engine runs** — an elastic pool, a shard
placed on a core with room — without a hand-written factory actor per core. `Main::addActor` works
before `start()` only, and `Actor::addRefActor` creates on the caller's own core (since 3.4, Huly QB-54).

### Public API

| Symbol | Signature | Source |
|---|---|---|
| `qb::spawn_on` | `[T<A, Args...>] task<spawn_result> spawn_on(ScopedCoroContext ctx, CoreId core, qb::duration timeout, Args... args)` | `spawn.h:561-591` |
| `qb::Spawner` | `class : ServiceActor<Spawner>` — add one to every core that accepts run-time creation: `engine.addActor<qb::Spawner>(core)` | `spawn.h:321-497` |
| `qb::spawn_result` | `struct { ActorId id; spawn_status status; explicit operator bool() const noexcept; }` — `true` for `spawned` only | `spawn.h:78-86` |
| `qb::spawn_status` | `enum class { spawned, refused, not_ready, unreachable }` | `spawn.h:61-71` |
| `qb::SpawnRequest` | `struct : Request<spawn_result>` — the exchange; the CALLING actor registers it and resolves it, as any `ask` exchange | `spawn.h:282-290` |

`spawn_on` asks the target core's `Spawner`, which runs `addRefActor<A>(args...)` **on its own
core** — the core's admission, the constructor and `onInit()` all run there — and answers once the
new actor is active. Only its id crosses back; no actor pointer crosses a core. The arguments are
taken by value, moved into a type-erased factory on the calling core and into the constructor on
the target core: any movable argument works (a `std::string`, a `std::vector`), none may refer to
the caller's state. The outcome:

- `spawned` — active: its `onInit()` returned true. `id.index()` is the target core.
- `refused` — the core admitted nothing: no slot left, a service of that tag already there, the core
  tearing down, a constructor that threw (the `Spawner` contains it: the core keeps running), or an
  `onInit()` that failed **before its first suspension** (the core rolls that admission back). `id` is
  invalid.
- `not_ready` — created, but not known active: an async init that failed after suspending, threw,
  or still runs when `timeout` passes on the target core or when the `Spawner` is killed, which
  answers what waits on it — or a `Spawner` that created it and ended at once, its answer unsent
  or unread (its core stopped on an error, its engine was stopped). `id` is valid; the actor
  manages its own lifecycle.
- `unreachable` — no `Spawner` took the request, and nothing was created: none on that core, a
  core the engine does not run, or one that ended before the request reached it. A fact, never the
  end of a wait: read at once when no `Spawner` holds that core's service id (nothing is sent), and
  every 100 ms while the request waits, of the `Spawner` it was sent to — one built on the core
  afterwards was not asked, and creates nothing for it.

`timeout` is the `Spawner`'s wait for the new actor's `onInit()`, on the **target** core's clock.
The caller sets no deadline of its own: it returns the `Spawner`'s answer, however late a stalled
host delivers it. (It used to time its own ask, `timeout` plus 250 ms, and to call the core
`unreachable` at the expiry: on a target core that stalled past it, the actor was created, alive,
and its id never reached the caller.) The answer says what the actor is when it is written,
whatever the wait saw: a core held past `timeout` does not report `not_ready` an actor that is
active, nor `spawned` one that ended itself meanwhile. A `timeout` of zero or less sets no deadline
of the `Spawner`'s either; the target core's activation deadline still ends an init that never
completes.

A killed `Spawner` answers what waits on it, then leaves once every core it told what an actor is
has read it — each is asked, behind the answers, a question the core itself answers: such an answer
is read before it is read as gone, however slowly the caller's core reads. One that ends at once —
a terminal signal, when its engine is stopped; a `kill()` called on it directly; its core stopping
on an error — answers nothing more and waits for nobody; what it had pushed may still be on its core: `spawn_on` then
returns what the request itself says — `not_ready` and the id for an actor created, `refused` for a
refusal that never left, `unreachable` when nobody took it. The request leaves at the caller's next
pass, which no pump of the loop stands in for: from an `onInit()` every core has built its actors
by then; a caller killed meanwhile gets `cancelled_error`, whatever the target core runs. One
limit: two engines alive at once in one process that both run a `Spawner` on the same core index
hold the same id, and a caller cannot tell them apart — a `spawn_on` whose own engine has none on
that core, or whose `Spawner` ends without answering it, waits for as long as a `Spawner` of the
other engine born before the request lives.

Whatever `timeout` says, the target core bounds an `onInit()` that suspends by its activation
deadline (`qb::VirtualCore::activation_deadline_ns`, 5 s by default, as for every actor; 0 disables
it): an init that outlasts it is failed by the core and answered `not_ready`.

<!-- src: qb/src/qb/core/patterns/spawn.h:61-591; qb/tests/core/system/patterns/spawn-on.cpp:826-1920 -->

### Example

```cpp
class Pool : public qb::Actor {
public:
    qb::io::async::task<bool> onInit() override {
        registerEvent<qb::SpawnRequest>(*this);      // so spawn_on's answer resolves here
        spawn([](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            auto w = co_await qb::spawn_on<Worker>(ctx, 2, 1s, std::string("shard-7"));
            if (w)
                ctx.push_to<Job>(w.id);              // active on core 2
        });
        co_return true;
    }
    void on(qb::SpawnRequest &e) { resolve_ask(e); }
};
// main: engine.addActor<qb::Spawner>(2); before start()
```
<!-- src: qb/tests/core/system/patterns/spawn-on.cpp:826-849 -->

---

## Using patterns inside `onInit()`

The awaitable patterns work during actor activation: obtain the context with `Actor::context()` and
`co_await` directly in `onInit()`. Replies reach the still-*Activating* asker through the
continuation registry (`qb/src/qb/core/Actor.h:1567-1583`,
`qb/src/qb/core/Event.h:870-874`). The init suite exercises `ask`, `ask_retry`, `ask_all`,
`ask_any`, `ask_guarded`, `ask_quorum`, `ask_by`, `run_saga` and `rate_limiter` all inside `onInit()`
(`qb/tests/core/system/init/init-patterns.cpp:111-113,172,209,269,304,336,376,407,512`).

```cpp
qb::io::async::task<bool> onInit() override {
    auto r = co_await qb::ask(context(), _peer, Cfg{1}, 30ms);   // ask during activation
    co_return true;
}
```
<!-- src: qb/tests/core/system/init/init-patterns.cpp:111-113 -->

---

## When to use which pattern

| Goal | Pattern | Entry point |
|---|---|---|
| One typed round-trip to one actor | request/reply | `qb::ask` + `qb::answer` (`request.h:337,490`) |
| Bound the total latency of a request chain | request/reply | `qb::ask_by` + `qb::deadline` (`request.h:442,382`) |
| Ask many, need every reply | scatter-gather | `qb::ask_all` (`scatter.h:59`) |
| Ask many, fan out without overwhelming a downstream | scatter-gather | `qb::ask_all(…, max_in_flight)` (`scatter.h:113`) |
| Ask many, fastest reply wins (hedged) | scatter-gather | `qb::ask_any` (`scatter.h:143`) |
| Ask many, need a majority / first `k` | scatter-gather | `qb::ask_quorum` (`scatter.h:292`) |
| Is an actor alive? | discovery | `qb::ping` (`discovery.h:192`) |
| Find all live actors of a type | discovery | `qb::require<T>` (`discovery.h:224`) |
| Multi-step workflow with rollback | saga | `qb::run_saga` + `qb::SagaScope` (`saga.h:145,45`) |
| Survive transient timeouts | resilience | `qb::ask_retry` (`resilience.h:468`) |
| Fail fast when a dependency is down | resilience | `qb::ask_guarded` + `qb::CircuitBreaker` (`resilience.h:560,125`) |
| Throttle call rate | resilience | `qb::rate_limiter` (`resilience.h:280`) |
| Cap concurrent calls to a resource | resilience | `qb::bulkhead` (`resilience.h:372`) |
| One request, many replies | streaming | `qb::ask_stream` + `qb::yield_answer` / `qb::end_stream` (`streaming.h:333,369,385`) |
| Fan an event to many subscribers (per core) | pub/sub | `qb::PubSub<Topic>` (`pubsub.h:268`) |
| Restart child actors on failure | supervision | `qb::Supervisor` + `qb::SupervisedActor` (`supervisor.h:147,88`); `qb::supervision::watch` also restarts a child that died without `stop()` (`:56`) |
| Distribute work across workers | routing | `qb::WorkerPool` (`routing.h:48`) |
| Answer a retried request without running its side effect again | idempotency | `qb::answer_idempotent` + `qb::dedup_map` (`idempotency.h:317,94`) |
| Batch small items into one costly action | aggregation | `qb::batcher` (`aggregate.h:67`) |
| Create an actor on another core while the engine runs | run-time creation | `qb::spawn_on` + `qb::Spawner` (`spawn.h:563,321`) |

---

## Pitfalls

- **`answer`'s `fn` must not throw.** A throwing actor handler terminates the worker core; there is no
  per-event exception containment on the steady-state dispatch path. Validate before `answer`, or
  carry failure in the response payload (`request.h:479-487`).
- **Capture by value, never `this`.** The scope token bounds a coroutine's lifetime but does not make
  actor-member access legal after a `co_await` (`qb/src/qb/core/Actor.h:1531-1533`). The
  long-lived resilience helpers (`CircuitBreaker`, `rate_limiter`, `bulkhead`) are held by
  `std::shared_ptr` and captured by value so they outlive the actor
  (`resilience.h:116-119`, `:269-272`, `:361-363`).
- **`batcher` is the exception:** hold it as an actor member and let `on_flush` reference the actor;
  the scope-bound timer guarantees no post-death flush (`aggregate.h:54-64`).
- **Pub/sub is per core.** A publication reaches only subscribers on the bus's own `VirtualCore`; add
  a bus per core for cross-core topics (`pubsub.h:227-229`).
- **Supervision is cooperative by default.** A child must call `stop()` (or
  `notify_supervisor_down()`); a child that dies silently is not auto-restarted
  (`supervisor.h:136-146`) — unless the supervisor runs in `qb::supervision::watch` mode, which
  restarts a child gone for any reason.
- **`spawn_on` needs a `Spawner` there, and an asker that registers `qb::SpawnRequest`.** Without the first the
  result is `unreachable`, at once. Without the second the answer is a dead letter at the asker once it is
  active, and `spawn_on` does not return for as long as the `Spawner` lives — then says `not_ready`, with the id
  — while the actor was created all the same. A cancelled `spawn_on` likewise leaves a created actor to its own
  lifecycle
  (`spawn.h:521-522`).
- **A bounded `ask_stream` buffer fails loudly.** If the responder outruns `capacity`, `next()`
  throws `stream_overflow_error` rather than silently dropping chunks (`streaming.h:89-94`,
  `streaming.h:126-137`).

## See also

- `examples/04-patterns/` — ten runnable programs that between them exercise all twelve headers on this page: `01-pubsub` (`pubsub.h`), `02-supervisor` (`supervisor.h`), `03-worker-pool` (`routing.h`), `04-scatter-gather` (`request.h`, `scatter.h`), `05-resilience` (`resilience.h`), `06-streaming` (`streaming.h`), `07-saga` (`saga.h`), `08-batching-and-idempotency` (`aggregate.h`, `idempotency.h`), `09-discovery` (`discovery.h`) and `10-spawn-on` (`spawn.h`). The `### Example` snippets on this page are illustrative; those programs are compiled and run.
- [Actor patterns](./patterns.md) — the hand-rolled designs (FSM, registry, request/response, supervision) this library packages as ready-made primitives.
- [qb-io coroutines](../3_qb_io/coroutines.md) — `task`, awaiters, and the cancellation model the awaitable patterns build on.
- [Writing actors with `qb::Actor`](./actor.md) · [Event messaging](./messaging.md) — the `Actor`/event primitives every pattern composes.
