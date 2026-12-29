# Migration guide

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported)

Move an existing codebase to qb: from hand-rolled `std::thread` + locked queues to actors, and from the pre-2.0 `qb::Timestamp`/`qb::Duration` time types to the `qb::duration`/`qb::mono_time`/`qb::wall_time` chrono model.

**Prerequisites:** [Getting started](./getting_started.md) — **See also:** [The actor model](../2_core_concepts/actor_model.md), [Inter-actor messaging](../4_qb_core/messaging.md), [The threading model](../2_core_concepts/threading_model.md), [Time vocabulary](../0_foundations/time.md)

## Summary

This guide covers the migrations that adopters hit most often.

1. **Threads to actors.** You have shared state guarded by a mutex, one or more worker threads, and a `std::queue` (plus condition variable) carrying work between them. The actor model replaces all three: state is owned by one actor, work is an event, and the queue and locks disappear. This section maps each primitive to its actor-model equivalent and walks one worker-pool example through the rewrite.

2. **The pre-2.0 time types to the canonical chrono model.** qb 2.0 retired `qb::Timestamp`, `qb::Duration`, and `qb::TimePoint` in favor of three `std::chrono` aliases: `qb::duration`, `qb::mono_time`, and `qb::wall_time`. This section gives a concrete old-to-new mapping so call sites compile against the current API.

3. **The synchronous `onInit()` to the async-init APIs.** `onInit()` is a coroutine, and `addRefActor<T>()` returns a phase-aware `ActorHandle<T>` instead of a raw pointer.

4. **`Event::id_type` in 3.0.** It stopped depending on `NDEBUG`, so a Debug consumer and a Release `libqb-core` finally agree on the event header. Two breaks, with different blast radii: the `id_type` return type changes **in Debug only** (a Release-only CI stays green), while `qb::type_id<T>()` now requires a complete type **in every build mode**, which breaks the common `ServiceActor<struct MyTag>` spelling everywhere. Read this one even if you never named `id_type`.

5. **The remaining 3.0 source breaks.** Nine mechanical ones, each a compile or configure error with a fixed edit: the qbm include prefix, nlohmann no longer being bundled, the retired `.tpp`/`.inl` headers, `<cube.h>`, the vendored libev's rename to `qev`, `std::to_string(uuids::uuid)`, `SO_NOSIGPIPE` on Linux, the unprefixed socket macros, and qbm-redis `client_kill()`. Part 5 lists them in descending order of how many call sites each touches.

6. **From 3.3 to 3.4.** Ordinary code compiles unchanged. Part 6 lists the few spellings that do not compile any more, then what compiles and behaves otherwise: read that second table even if your build is green.

The first three are not all-or-nothing. An actor can call into existing synchronous code, and the time aliases are plain `std::chrono` types, so a partial port still compiles and runs. The fourth and fifth are hard 3.0 breaks; they are small, and every one of them is a compile or configure error rather than a silent one. The sixth is for a program that already runs on 3.3.

## Part 1 — From threads and locked queues to actors

### Concepts

The actor model removes the three building blocks of a manual threading design and replaces each with one framework concept.

- A **shared object behind a mutex** becomes an **actor** that owns the state outright. Because exactly one `VirtualCore` thread runs a given actor's handlers, and it runs them one at a time, there is no concurrent access to guard. The mutex has no counterpart — there is nothing to lock.
- A **`std::queue` plus condition variable** becomes the actor's **mailbox**. You do not manage it. `push<Event>(dest, …)` enqueues a message; the engine delivers it to the destination's `on(const Event&)` handler. Cross-core delivery rides a lock-free MPSC queue with no code change.
- A **worker thread** becomes a **`VirtualCore`**. You do not spawn it. `qb::Main` starts one worker thread per core you placed actors on; `addActor<T>(coreId, …)` decides which thread runs an actor.

The behavioral contract that makes this safe: an actor handler runs to completion on its core's event-loop thread before the next event is delivered, so a handler must never block. Long or blocking work is offloaded — see the pitfalls below.

For the full model see [The actor model](../2_core_concepts/actor_model.md); for delivery semantics see [Inter-actor messaging](../4_qb_core/messaging.md); for how cores map to threads see [The threading model](../2_core_concepts/threading_model.md).

### Mapping table

| Manual threading construct | qb actor-model equivalent | Notes |
|---|---|---|
| `std::mutex` / `std::lock_guard` guarding an object | An actor owning that object | One core runs an actor's handlers serially; there is no concurrent access, so no lock. |
| `std::queue<Work>` + `std::condition_variable` | The actor mailbox + `push<Event>` | The engine owns the queue and wakes the consumer; you send events, not work items. |
| `std::thread` / a thread pool | `qb::VirtualCore` worker threads | `qb::Main` spawns one thread per used core; `addActor<T>(coreId, …)` places actors. |
| `worker.join()` | `engine.join()` | Blocks the calling thread until every actor has terminated. |
| `std::atomic<bool> running` flag, then `notify` to stop | `push<qb::KillEvent>(id)` / `kill()` | The default `KillEvent` handler terminates the actor gracefully after the current handler. |
| `std::future` / `std::promise` for a result | A reply event back to the requester | The handler answers with `push<ResultEvent>(requester, …)` or `reply(event)`. |
| `std::thread::hardware_concurrency()` fan-out | Actors placed across `CoreId`s | Distribute by passing different `CoreId` values to `addActor`. |
| Polling loop / `sleep_for` between iterations | `qb::ICallback::on(qb::LoopEvent const&)` or `qb::io::async::callback` | A per-loop tick or a one-shot non-blocking timer on the same core. |
| Manual `errno` / return-code propagation across threads | An error event, or an unhandled exception caught by the core | See [Error handling](./error_handling.md). |

`push` and `send` differ: `push<_Event>(dest, …)` returns a reference to the queued event and guarantees ordered delivery from one source to one destination; `send<_Event>(dest, …)` is unordered and fire-and-forget, and is conventionally reserved for trivially-destructible events — a rule the compiler holds you to only for `qb::EventQOS0`-derived ones. Prefer `push`.
_(`push` `qb/src/qb/core/Actor.h:1084-1089,1140`; `send` `:1149-1153`, `:1163`.)_

### Before: a hand-rolled worker

A common pattern: a producer thread feeds work items through a locked queue to a worker thread, which mutates shared state.

```cpp
// before.cpp — manual threads, queue, mutex, condition variable
#include <condition_variable>
#include <mutex>
#include <queue>
#include <thread>

struct Job {
    int id;
    int amount;
};

class Worker {
    std::queue<Job>         _jobs;
    std::mutex              _m;
    std::condition_variable _cv;
    bool                    _stop = false;
    long                    _total = 0;   // shared state, guarded by _m

public:
    void submit(Job j) {
        {
            std::lock_guard<std::mutex> lock(_m);
            _jobs.push(j);
        }
        _cv.notify_one();
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(_m);
            _stop = true;
        }
        _cv.notify_one();
    }

    void run() {
        for (;;) {
            std::unique_lock<std::mutex> lock(_m);
            _cv.wait(lock, [&] { return _stop || !_jobs.empty(); });
            if (_stop && _jobs.empty())
                return;
            Job j = _jobs.front();
            _jobs.pop();
            lock.unlock();           // do the work outside the lock
            _total += j.amount;      // ... but _total still needs the lock
        }
    }
};
```

### After: the same logic as actors

The queue, the mutex, the condition variable, and the explicit thread all disappear. A `Job` becomes an event; `_total` is private actor state touched only by the worker's own handler.

```cpp
// after.cpp — actors
// src: examples/01-actors/01-hello-actor.cpp (structure),
//      qb/readme/6_guides/getting_started.md (idioms)
#include <qb/actor.h>   // qb::Actor, qb::ActorId
#include <qb/event.h>   // qb::Event
#include <qb/io.h>      // qb::io::cout
#include <qb/main.h>    // qb::Main

// A job is an event.
struct JobEvent : qb::Event {
    int job_id;               // Event::id is a framework routing field
    int amount;
    JobEvent(int i, int a) : job_id(i), amount(a) {}
};

// The worker owns the state that used to sit behind the mutex.
class WorkerActor : public qb::Actor {
    long _total = 0;   // no lock: only this actor's handlers touch it

public:
    qb::io::async::task<bool> onInit() final {
        registerEvent<JobEvent>(*this);   // subscribe; KillEvent is automatic
        co_return true;
    }

    void on(const JobEvent &job) {
        _total += job.amount;             // runs serially on this core
        qb::io::cout() << "job " << job.job_id << " -> total " << _total << '\n';
    }
};

// The producer sends jobs, then asks the worker to stop.
class ProducerActor : public qb::Actor {
    qb::ActorId _worker;

public:
    explicit ProducerActor(qb::ActorId worker) : _worker(worker) {}

    qb::io::async::task<bool> onInit() final {
        for (int i = 0; i < 3; ++i)
            push<JobEvent>(_worker, i, (i + 1) * 10);   // enqueue, ordered
        push<qb::KillEvent>(_worker);                   // graceful stop
        kill();                                         // stop self
        co_return true;
    }
};

int main() {
    qb::Main engine;

    qb::ActorId worker = engine.addActor<WorkerActor>(0);
    if (!worker.is_valid())
        return 1;
    engine.addActor<ProducerActor>(0, worker);

    engine.start();                 // spawns one thread per used core
    engine.join();                  // blocks until both actors terminate
    return engine.hasError() ? 1 : 0;
}
```

The manual `Job` may keep a field called `id`. A derived `qb::Event` may not: `Event::id`
is a routing field, and the event-construction guard rejects an accessible shadow. The
migrated payload uses `job_id` consistently. <!-- src: qb/src/qb/core/Event.h:1216-1223 -->

Notes on the translation:

- `submit(Job)` became `push<JobEvent>(worker, …)`. The engine owns the queue; there is no `notify`.
- `_total` lost its mutex. Only `WorkerActor::on(const JobEvent&)` reads or writes it, and that handler runs serially on one core, so the data race the lock prevented cannot occur.
- `stop()` and the `_stop` flag became `push<qb::KillEvent>(worker)`. Every actor is auto-subscribed to `qb::KillEvent` at construction, and the default handler calls `kill()`. _(`qb/src/qb/core/VirtualCore.cpp:292-335; qb/src/qb/core/Actor.cpp:715-717`; [Getting started](./getting_started.md).)_
- `run()`, the loop, and `_cv.wait` are gone. The event loop inside the `VirtualCore` is the loop.
- `std::thread` and `join()` became `engine.start()` and `engine.join()`.

### Scaling out

To run the worker on a different core than the producer, pass a different `CoreId` to `addActor`:

```cpp
qb::ActorId worker = engine.addActor<WorkerActor>(1);     // core 1
engine.addActor<ProducerActor>(0, worker);                // core 0
```

Cross-core `push` is delivered over a lock-free queue; the code above is unchanged. See [The threading model](../2_core_concepts/threading_model.md).

### Pitfalls

- **Do not block inside a handler.** A handler holds its core's event-loop thread until it returns; blocking stalls every actor on that core.
  The `callback` overloads invoke inline or schedule on the current thread's loop; neither offloads a blocking call. _(`qb/src/qb/io/async/io.h:1925-1961`)_
  Use a non-blocking API, `co_await ctx.offload(fn, copied_values...)` from an actor coroutine, or a worker actor explicitly placed on another core that returns a result event. See [Asynchronous operations inside actors](../5_core_io_integration/async_in_actors.md). _(`qb/src/qb/core/Actor.h:2449-2479`.)_
- **Do not share an actor's state with other threads.** The no-lock guarantee holds only because one core touches the state. Reintroducing a raw pointer, a `std::shared_ptr` to mutable data, or a global shared with non-actor code reintroduces the data race. Communicate by sending events.
- **`addActor` can fail — and *how* depends on the path.** The pre-start `Main::addActor<T>(coreId, …)` overload does **not** run `onInit()`; it returns `qb::ActorId::NotFound` (the default-constructed, invalid ID) only when the pre-start ordinary ID reservation reaches its limit or a duplicate service `Tag` is registered. An `onInit()` that returns `false` for a pre-start actor is detected at startup: the engine flags that core `VirtualCore::Error::BadActorInit`, the core fails to start, and you observe it via `hasError()` after the run — not through the returned ID. The runtime `addRefActor` / `addActor(…)` path starts `onInit()` at add time: a synchronous `false` gives an invalid result; a suspended init first yields a valid ID or handle, then can fail asynchronously (`ready_async()` returns false and `get()` becomes null). Since 3.3 a core with no actor slot left refuses construction before `onInit()`. Guard every returned ID with `is_valid()`, and gate startup with `hasError()`. _(`qb/src/qb/core/Main.h:1193-1232`, `qb/src/qb/core/Main.h:1244-1250`; `qb/src/qb/core/Main.cpp:710-744`; `qb/src/qb/core/VirtualCore.h:136`; `qb/src/qb/core/VirtualCore.cpp:1341-1375`; `qb/src/qb/core/VirtualCore.h:1531-1535`; `qb/src/qb/core/ActorId.h:435,536-537`; [Error handling](./error_handling.md).)_
- **Add every actor before `start()`.** Actors are constructed on their worker thread when the engine starts; `addActor` must be called beforehand.
- **A periodic task is not a `sleep` loop.** Replace a polling thread with `qb::ICallback` (`on(qb::LoopEvent const&)` runs once per loop iteration), or schedule a one-shot callback with a **positive** `qb::duration`. Both execute on the owning core; their bodies must return quickly and never block. `callback(fn)` without a delay calls `fn` inline instead of scheduling it. _(`qb/src/qb/core/ICallback.h:170` is the `on(qb::LoopEvent const&)` hook, `:94` says it runs on every loop iteration, `:16-19` is the non-blocking contract; `qb/src/qb/io/async/io.h:1925-1946,1949-1961` distinguishes the callback overloads.)_

## Part 2 — From the pre-2.0 time types to the chrono model

### Concepts

qb 2.0 replaced the framework-specific time classes with three `std::chrono` aliases. They are the single source of truth across qb and every module; the [time vocabulary](../0_foundations/time.md) page owns their full definition. In brief:

| Alias | Underlying type | Use for |
|---|---|---|
| `qb::duration` | `std::chrono::nanoseconds` | Every timeout, delay, TTL, interval, and latency value in public APIs. |
| `qb::mono_time` | `std::chrono::steady_clock::time_point` | Deadlines, timers, the event-loop "now", latency, RTT — immune to NTP/DST. |
| `qb::wall_time` | `std::chrono::system_clock::time_point` | Dates, expiry, JWT `exp`/`nbf`, TLS validity, logs, wire formats. |

_(`qb/src/qb/system/time.h:96,99,102`.)_

Two design points drive the migration:

- **A `qb::duration` rejects a bare integer.** It accepts any finer-or-equal `std::chrono` literal implicitly (`30s`, `100ms`, `5us`) but a raw `int` does not convert, so a seconds-versus-milliseconds unit confusion cannot compile. Wherever old code passed a number, pass a chrono literal. _(`qb/src/qb/system/time.h:8-11`.)_
- **`mono_time` and `wall_time` are distinct types.** Subtracting a wall instant from a monotonic one does not compile. Pick `mono_time` for anything you measure or schedule against (deadlines, elapsed time, RTT) and `wall_time` for anything tied to the calendar (expiry, logs, wire timestamps). _(`qb/src/qb/system/time.h:18-20`.)_

The literal operators (`30s`, `100ms`, `5us`, …) are pulled into `qb` through `inline namespace qb::time_literals`, so call sites can write them after `#include <qb/system/time.h>` with no extra `using`. _(`qb/src/qb/system/time.h:116-120`.)_

> **Retired tokens — never reintroduce them.** `qb::Timestamp`, `qb::Duration`, and `qb::TimePoint` no longer exist anywhere in the framework; the canonical replacements are defined in `<qb/system/time.h>`. Any reference to them is pre-2.0 code that must be ported. The documentation anti-drift guard rejects these tokens everywhere except the migration, contributing, and changelog surfaces. _(`qb/src/qb/system/time.h:93-102`; `qb/scripts/doc-lint.sh:92` (the token list), `qb/scripts/doc-lint.sh:94-99` (the three allowed surfaces).)_

### Old-to-new mapping table

| Pre-2.0 construct | qb 2.0 replacement | Header / note |
|---|---|---|
| `qb::Duration` (a span) | `qb::duration` (`std::chrono::nanoseconds`) | `<qb/system/time.h>` |
| `qb::Timestamp` / `qb::TimePoint` used as a deadline, timer base, or elapsed-time anchor | `qb::mono_time` (`steady_clock::time_point`) | Monotonic; immune to clock steps. |
| `qb::Timestamp` / `qb::TimePoint` used as a date, expiry, or wire timestamp | `qb::wall_time` (`system_clock::time_point`) | Calendar time. |
| `Timestamp::now()` for a monotonic anchor | `qb::mono_now()` | Returns `qb::mono_time`. |
| `Timestamp::now()` for a wall-clock instant | `qb::wall_now()` | Returns `qb::wall_time`. |
| `Duration::seconds(n)` / `fromSeconds(n)` | `std::chrono::seconds(n)` (or the literal `n` s, e.g. `30s`) | Implicitly converts to `qb::duration`. |
| `Duration::milliseconds(n)` | `std::chrono::milliseconds(n)` / `100ms` | Implicitly converts to `qb::duration`. |
| `Duration::microseconds(n)` | `std::chrono::microseconds(n)` / `5us` | Implicitly converts to `qb::duration`. |
| `someDuration.seconds()` / `.toSeconds()` | `std::chrono::duration_cast<std::chrono::seconds>(d).count()` | Explicit cast; `count()` yields the integer. |
| `someDuration.milliseconds()` | `std::chrono::duration_cast<std::chrono::milliseconds>(d).count()` | |
| `Timestamp::epochSeconds()` on a wall instant | `qb::unix_seconds(tp)` | `int64_t` seconds since the Unix epoch. _(`time.h:175`.)_ |
| `Timestamp::epochMillis()` | `qb::unix_millis(tp)` (also `unix_micros`, `unix_nanos`) | `int64_t` since the Unix epoch. _(`time.h:181`.)_ |
| `Timestamp::fromEpochSeconds(s)` | `qb::wall_from_unix_seconds(s)` | Returns `qb::wall_time`. _(`time.h:208`.)_ |
| `Timestamp::fromEpochMillis(ms)` | `qb::wall_from_unix_millis(ms)` | Returns `qb::wall_time`. _(`time.h:215`.)_ |
| `timestamp.toString(fmt)` / custom date formatting | `qb::format_utc(tp, fmt)` — strftime-compatible, UTC | Empty string on failure. _(`time.h:730`.)_ |
| ISO-8601 string from a timestamp | `qb::to_iso8601(tp)`, returning `"YYYY-MM-DDTHH:MM:SSZ"` | _(`time.h:808`.)_ |
| Parsing a date string | `qb::parse_utc(str, fmt)` / `qb::from_iso8601(str)` | Returns `std::optional<qb::wall_time>` (`nullopt` on error), UTC only. _(`time.h:816,838`.)_ |
| `Duration::zero()` / a "no timeout" sentinel | `qb::duration::zero()` | Inherited from `std::chrono::nanoseconds`. |
| A hand-rolled scope timer | `qb::ScopedTimer` / `qb::LogTimer` | Monotonic; callback receives a `qb::duration`. _(`time.h:1317,1368`.)_ |
| A raw RDTSC / CPU-counter read | `qb::tsc_ticks()` | Per-core, uncalibrated — micro-benchmark deltas only, **not a clock**. _(`time.h:1251`.)_ |

### Before and after

```cpp
// before.cpp — pre-2.0 time types (illustrative; these types no longer exist)
qb::Duration  timeout  = qb::Duration::milliseconds(500);
qb::Timestamp start    = qb::Timestamp::now();
// ... work ...
qb::Duration  elapsed  = qb::Timestamp::now() - start;
long          secs     = elapsed.seconds();
qb::Timestamp deadline = start + qb::Duration::seconds(30);
```

```cpp
// after.cpp — canonical chrono model
// src: qb/src/qb/system/time.h
#include <qb/system/time.h>   // qb::duration, qb::mono_time, qb::mono_now

// REQUIRED for the `500ms` / `30s` suffixes below. The header declares the inline
// namespace qb::time_literals (time.h:118-120), but a chrono literal is only found by
// unqualified lookup once it is brought into scope — without this line the block fails
// with: no matching literal operator for call to 'operator""ms'.
using namespace qb::time_literals;

qb::duration  timeout  = 500ms;                  // bare-int rejected; literal accepted
qb::mono_time start    = qb::mono_now();         // monotonic anchor for elapsed time
// ... work ...
qb::duration  elapsed  = qb::mono_now() - start; // mono - mono -> qb::duration
auto          secs     =
    std::chrono::duration_cast<std::chrono::seconds>(elapsed).count();
qb::mono_time deadline = start + 30s;            // schedule against monotonic time
```

A wall-clock example — formatting an expiry for a log line or a wire field:

```cpp
// src: qb/src/qb/system/time.h
#include <qb/system/time.h>
using namespace qb::time_literals;                    // required for the `24h` suffix

qb::wall_time expiry = qb::wall_now() + 24h;          // 24h from now, wall clock
std::string   iso    = qb::to_iso8601(expiry);        // "YYYY-MM-DDTHH:MM:SSZ"
std::int64_t  exp_s  = qb::unix_seconds(expiry);      // for a JWT exp claim, say
```

### Where the types show up in qb APIs

The migration matters because the framework's own surfaces take these types. A few you will meet immediately:

- `CoreInitializer::setLatency(qb::duration latency = qb::duration::zero())` — the maximum the event loop waits when idle; the default `zero()` is the busy-spin, lowest-latency mode (100% CPU on the core), and a positive value lets the idle core park to trade latency for CPU, a second at most per park since 3.4. _(`qb/src/qb/core/Main.h:295-318`.)_
- Socket and async timeouts take `qb::duration` (for example `tcp::socket::connect(qb::io::endpoint const &ep, qb::duration wtimeout)`); a non-positive value is clamped to a single poll, not "wait forever." _(`qb/src/qb/io/tcp/socket.h:167-170`; the clamp is `qb/src/qb/io/system/sys__socket.cpp:1061`.)_
- `qb::lockfree::SpinLock::trylock_for(qb::duration)` and `trylock_until(qb::mono_time)`. _(`qb/src/qb/system/lockfree/spinlock.h:135-136,171-172`.)_

### Pitfalls

- **Do not pass a bare integer to a `qb::duration` parameter.** `setLatency(100)` does not compile by design; write `setLatency(100us)` (or `std::chrono::microseconds(100)`). This is the unit-confusion guard, not a defect. _(`qb/src/qb/system/time.h:8-11`.)_
- **Do not mix the two instant clocks.** You cannot subtract a `qb::wall_time` from a `qb::mono_time`; the compiler rejects it. Measure and schedule with `mono_time`; record dates and expiry with `wall_time`. Converting between them means going through a Unix-epoch scalar (`unix_seconds` / `wall_from_unix_seconds`) and accepting that the wall clock can step. _(`qb/src/qb/system/time.h:18-20`.)_
- **`tsc_ticks()` is not a clock.** It is monotonic per core but uncalibrated and not comparable across cores or to either clock. Use it only for single-thread micro-benchmark deltas. _(`qb/src/qb/system/time.h:1247-1251`.)_
- **`format_utc` and `parse_utc` use UTC.** Formatting uses calendar arithmetic and `strftime` for names. It returns an empty string on failure. For custom formats, `parse_utc` uses `std::get_time`, which can leave input unread. `from_iso8601` checks the entire timestamp. Both parsers return `std::nullopt` on failure. _(`qb/src/qb/system/time.h:729-864`.)_
- **`Actor::time()` returns a raw `uint64_t`, not a chrono type.** It is the core's cached epoch-nanosecond count (sourced from `qb::wall_now()`), constant within one handler or `on(qb::LoopEvent const&)` invocation; it is not a `qb::mono_time` or `qb::wall_time`. For a fresh high-precision wall instant use `qb::unix_nanos(qb::wall_now())`. _(`qb/src/qb/core/Actor.h:810-828`.)_

## Part 3 — From the synchronous `onInit()` to the async-init APIs

3.0 made two **source-incompatible** changes to the actor API, and every release since carries
them. Both are mechanical to adopt.

### `onInit()` is now a coroutine

`Actor::onInit()` changed from `bool onInit()` to `qb::io::async::task<bool> onInit()`. Replace the
return type and turn each `return` into `co_return`:

```cpp
// Before (qb 2.0)
bool onInit() override {
    registerEvent<MyEvent>(*this);
    if (!acquire()) return false;
    return true;
}

// After
qb::io::async::task<bool> onInit() override {
    registerEvent<MyEvent>(*this);
    if (!acquire()) co_return false;
    co_return true;
}
```

A purely synchronous init needs nothing more than the signature + `co_return` swap — it still
completes in one step and pays none of the suspended-init machinery. The new power is that `onInit()`
**may now `co_await`** — sleep, `qb::ask` a peer for its configuration, or run a pattern — without
blocking the core:

```cpp
qb::io::async::task<bool> onInit() override {
    registerEvent<Reply>(*this);
    auto cfg = co_await qb::ask(context(), config_service, ConfigReq{}, 2s);
    _setting = cfg.response;
    co_return true;
}
```

While a suspended `onInit()` is in flight the actor is **Activating**: inbound unicast business
events are stashed and replayed FIFO once it activates (broadcasts and `KillEvent` still pass
through), bounded by `qb::VirtualCore::activation_deadline_ns` (default 5 s). Use `context()` so a
kill during init unwinds the coroutine cleanly. `co_return false` or an uncaught exception still
fails init and removes the actor. Query `is_active()` (alive **and** activated) where you previously
relied only on `is_alive()`.

### `addRefActor<T>()` returns `ActorHandle<T>`, not `T*`

`addRefActor<T>()` (and `addRefHandle<T>()`, the same call marked `[[nodiscard]]`) now return a phase-aware
`qb::ActorHandle<T>` (alias `RefActorHandle<T>`) instead of a raw `T*`:

```cpp
// Before
ChildHelper *child = addRefActor<ChildHelper>(args);   // raw, could dangle after kill()
child->doWork();

// After
auto child = addRefActor<ChildHelper>(args);           // qb::ActorHandle<ChildHelper>
if (child.valid()) push<Task>(child.id(), ...);          // stashed if Activating
if (child.ready()) child->doWork();                    // direct call only when active
// async-init child: if (co_await child.ready_async(context())) child->doWork();
```

The handle never dangles: `get()` resolves the live actor on demand and returns
`nullptr` while it is Activating, after a failed init, or once it died. `operator->` requires
`ready()` and asserts in debug when unavailable (`Actor.h:2660-2665`). Code that already used
`addRefHandle<T>()` + `RefActorHandle<T>` keeps compiling unchanged.

## Part 4 — `Event::id_type` is now one type in every build mode

**Who is affected:** two disjoint groups, and they break differently — measured, not assumed:

| what you wrote | 2.6 Release | 2.6 Debug | **3.0, both modes** |
|---|---|---|---|
| `Event::id_type` / `type_to_id<T>()` used as a `const char *` | already broken | compiled | **compile error** |
| `qb::type_id<Tag>()`, `ServiceActor<Tag>`, `getServiceId<Tag>()` with an **incomplete** `Tag` | compiled | compiled | **compile error** |

The first row is **Debug-only, and a Release-only CI stays green** — that is why it is written down
here rather than left to a build to find. The second row breaks in *every* mode, so any build will
catch it.

### What changed

`qb::Event::id_type` used to be selected by `NDEBUG`:

| | 2.6 Release (`NDEBUG`) | 2.6 Debug | **3.0, both modes** |
|---|---|---|---|
| `Event::id_type` | `qb::EventId` (`uint16_t`) | `const char *` | **`qb::EventId`** |
| `Event::type_to_id<T>()` returns | `EventId` | `const char *` (`typeid(T).name()`) | **`EventId`** |
| `id` at byte | 6 | 8 | **6** |
| `dest` / `source` at bytes | 8 / 12 | 16 / 20 | **8 / 12** |
| `sizeof(qb::Event)` | 64 | 64 | 64 |

`sizeof(qb::Event)` never moved — `Event` is cache-line aligned — but the *header* did, and events
are relocated across cores with `memcpy`. A consumer whose `NDEBUG` disagreed with the installed
`libqb-core` therefore read `dest` out of the payload and routed to a garbage `ActorId`, with no
diagnostic: it compiled, linked, agreed on `sizeof`, did not crash, and delivered nothing.
`CMAKE_BUILD_TYPE` unset — CMake's default — is one of the configurations that produced this.

### Fixing your code

**1. An id held or printed as a string.**

```cpp
// Before — compiles in Debug only, where id_type was const char *
const char *id = event.getID();
LOG_INFO("event " << id);

// After — the id is a 16-bit integer in every mode; ask for the name separately
const qb::Event::id_type id = event.getID();
LOG_INFO("event " << qb::event_type_name(id) << '#' << id);
```

`qb::event_type_name(id)` reverse-resolves a runtime id, and `qb::Event::type_to_name<T>()` gives
the same string from the type. Both work in every build mode and return the Itanium-mangled
`typeid(T).name()` — exactly what Debug printed before. An id no type owns yields
`"<unregistered>"`. Neither is on a routing path; they are for log lines and assertions.

**2. Your own `#ifdef NDEBUG` mirroring the old split.** Delete it. There is one representation
now, so a branch on `NDEBUG` can only reintroduce the defect:

```cpp
// Before
struct MyKey {
#ifdef NDEBUG
    using id_type = qb::EventId;
#else
    using id_type = const char *;
#endif
};

// After
struct MyKey { using id_type = qb::EventId; };
```

**3. A forward-declared service tag.** `qb::type_id<T>()` now reaches `typeid(T)` in every mode, so
`T` must be **complete**. This one compiled in *both* modes before 3.0 — the Release *and* the Debug
path of the tag lookup went through the counter and never touched `typeid` — so it is a new error
everywhere, not a Debug surprise. The commonly-copied one-liner declares the tag without defining
it and stops compiling with `'typeid' of incomplete type`:

```cpp
// Before — `struct MyTag` here DECLARES MyTag; it is never defined
class Registry : public qb::ServiceActor<struct MyTag> { … };

// After
struct MyTag {};
class Registry : public qb::ServiceActor<MyTag> { … };
```

The same applies to `Actor::getServiceId<Tag>()`, `Actor::registerIndex<Tag>()`,
`Actor::require<T>()`, `Actor::is<T>()`, `qb::require<T>()`, `ActorProxy::getType<T>()` and
`router::*::unsubscribe<T>()` — the paths that only ever *name* a type without constructing or
sizing it. Everything that already constructed `T` (`push`, `send`, `broadcast`, `registerEvent`)
required a complete type before and is unchanged.

### What you get back

Debug builds get *faster*, not slower: the router key stops being a pointer, so
`std::hash<const char *>` — a real call chain at `-O0` — becomes identity hashing. Measured on the
dispatch lookup itself over a 211-type table, the 16-bit key wins 9 rounds out of 9 (median −51 %);
at engine level that was −11 % ns/event on `messaging-api-oneway`. A Debug event also regains the
48 bytes of first-bucket payload capacity that Release always had (it was 40), and Release log
lines gain an event-type name they never had.

## Part 5 — The mechanical 3.0 breaks

The four parts above are ports: you rewrite code to a different shape. This part is the rest of the
3.0 break list — nine items that are pure edits. Every one is a compile error or a configure error,
none is silent, and each has exactly one correct fix. They are ordered by how many call sites they
touch, not by how interesting they are.

| # | What breaks | Who it touches | Fix |
|---|---|---|---|
| 5.1 | `#include <http/…>` → `<qbm/http/…>` (same for `pgsql`, `redis`) | every qbm consumer, every include line | mechanical prefix |
| 5.2 | nlohmann/json is no longer bundled | anyone who used `qb::json` without a system nlohmann | install the package |
| 5.3 | the `.tpp` / `.inl` headers are gone | anyone who included one directly | include the `.h` |
| 5.4 | `<cube.h>` is gone | anyone who used the umbrella | name the entry points |
| 5.5 | the vendored libev is `qev` | anyone who reached the C API or `<ev/…>` | rename the prefix |
| 5.6 | `std::to_string(uuids::uuid)` is gone | anyone who stringified a `qb::uuid` that way | `uuids::to_string` |
| 5.7 | `SO_NOSIGPIPE` is not defined on Linux | Linux code that named the macro | use `MSG_NOSIGNAL` |
| 5.8 | the unprefixed socket macros are off | Winsock-style code (`closesocket`, `SD_SEND`, …) | one option, or the `QB_` names |
| 5.9 | qbm-redis `client_kill()` returns a count | qbm-redis callers of that one command | change the `Reply<>` type |

### 5.1 The qbm include prefix

Every qbm header is reached as `<qbm/<module>/…>` in 3.0. In 2.6.0 the include root was the module's
*parent* directory — which only exists inside the development superproject — so the shipped spelling
was `<http/http.h>`. Module sources now live at `<module>/src/qbm/<module>/`, and `src/` **is** the
include root, so the same string works in the source tree and in an installed prefix
— `qb_package_include_root` (`qb/cmake/qbPackage.cmake:51-55`) decides both, and the module
registration (`qb/cmake/qbFunctions.cmake:1039-1046`) refuses to configure a module laid out any other
way.

```
t_http.cpp:1:10: fatal error: 'http/http.h' file not found
```

```cpp
// Before                              // After
#include <http/http.h>                 #include <qbm/http/http.h>
#include <http/middleware/cors.h>      #include <qbm/http/middleware/cors.h>
#include <redis/redis.h>               #include <qbm/redis/redis.h>
#include <pgsql/pgsql.h>               #include <qbm/pgsql/pgsql.h>
```

The CMake side does not move: the targets are still `qbm::http`, `qbm::pgsql`, `qbm::redis`, and an
installed module is still found with `find_package(qbm-http CONFIG REQUIRED)`. Installed headers land
under `<prefix>/include/qbm/<module>/`, and `<prefix>/include` now holds exactly `qb` and `qbm`.

### 5.2 nlohmann/json is no longer bundled

qb used to install its own copy of `nlohmann/json.hpp` whenever the build host had none. That copy
declared 3.12.0 while diverging from the tag, so it shared the `json_abi_v3_12_0` inline namespace
with a genuine 3.12.0 over different definitions. 3.0 deletes it: nlohmann is a real dependency,
resolved by `find_package(nlohmann_json 3.11)` with a pinned `FetchContent` fallback.

Nothing changes in your source. `qb::json` is still `nlohmann::json` — qb re-exports the namespace
(`qb/src/qb/json.h:282-283`), so there is no alias to update. What changes is provisioning:

- **A plain build or test run does not care.** With no system copy it fetches
  `QB_NLOHMANN_GIT_TAG` (`qb/cmake/qbConfig.cmake:119`, default `v3.12.0`).
- **An installable build needs a *real* system nlohmann.** A fetched target belongs to no export set,
  so `QB_INSTALL=ON` without one is a deliberate configure-time error
  (`qb/cmake/qbDependencies.cmake:505-513`) that names every way out:

  ```
  CMake Error at cmake/qbConfig.cmake:557 (message):
    [qb] nlohmann_json was not found on the system, so it would be fetched
    (v3.12.0, via QB_USE_SYSTEM_NLOHMANN=AUTO), but QB_INSTALL is ON.
  ```

  Fix it with `brew install nlohmann-json` / `apt install nlohmann-json3-dev`, or point
  `CMAKE_PREFIX_PATH` at a prefix that has one, or build with `QB_INSTALL=OFF`.
- **Consuming an installed qb needs the package too.** The generated `qbConfig.cmake` calls
  `find_dependency(nlohmann_json 3.11)` unconditionally — the call is written into its template,
  `qb/cmake/qbConfig.cmake.in`.

`QB_USE_SYSTEM_NLOHMANN` (`qb/cmake/qbConfig.cmake:189`) is the lever: `AUTO` (default) takes a system
copy when there is one, `ON` requires it, `OFF` always fetches.

### 5.3 The `.tpp` and `.inl` headers are gone

`.h` is now the only header extension in the framework and in every module, and
`qb/scripts/check-header-extensions.py` fails the build if one comes back — it rejects both the files
and any `#include` naming one. Nine files went: qb's `qb/core/Actor.tpp`, `Main.tpp`, `Pipe.tpp`,
`VirtualCore.tpp` and `qb/io/system/sys__inet_compat.inl`; qbm-http's `routing/router.tpp`; qbm-pgsql's
`resultset.inl`, `transaction.inl`, `transaction_coro.inl`.

The four qb `.tpp` files were **installed public headers** in 2.6.0, so this is the one item in Part 5
that a consumer could hit without ever having looked inside qb.

```
t_tpp.cpp:1:10: fatal error: 'qb/core/Actor.tpp' file not found
```

Template bodies moved to the tail of the `.h` that declares them — except `qb::Actor`'s, which moved
to the tail of **`VirtualCore.h`** (`qb/src/qb/core/VirtualCore.h:1499-1504`). Most of those bodies name
`VirtualCore::` in a nested-name-specifier and need a complete `qb::VirtualCore`, and `VirtualCore.h`
already includes `Actor.h` — so `Actor.h` can never host them. The body has to go where the include
cycle *closes*, which is a position, not a file you get to choose.

```cpp
// Before                                    // After
#include <qb/core/Actor.tpp>                 #include <qb/actor.h>   // or <qb/core/VirtualCore.h>
#include <qb/core/Main.tpp>                  #include <qb/main.h>    // or <qb/core/Main.h>
#include <qb/core/Pipe.tpp>                  #include <qb/core/Pipe.h>
#include <qb/core/VirtualCore.tpp>           #include <qb/core/VirtualCore.h>
#include <qbm/http/routing/router.tpp>       #include <qbm/http/routing/router.h>
#include <qbm/pgsql/resultset.inl>          #include <qbm/pgsql/resultset.h>
```

If you include the umbrella headers (`<qb/actor.h>`, `<qb/main.h>`, `<qb/io.h>`) there is nothing to
edit — they already pull the right files.

### 5.4 `<cube.h>` is gone

`cube.h` sat at the top of qb's installed include root — `<prefix>/include/cube.h`, the last generic
name in there — and did nothing but include `<qb/actor.h>`, `<qb/io.h>` and `<qb/main.h>`. 3.0 removes
it and ships no replacement umbrella.

```
t_cube.cpp:1:10: fatal error: 'cube.h' file not found
```

```cpp
// Before                    // After
#include <cube.h>            #include <qb/actor.h>   // qb-core
                             #include <qb/main.h>
                             #include <qb/io.h>      // qb-io
```

### 5.5 The vendored libev is `qev`

qb's libev fork is published standalone as [`isndev/qev`](https://github.com/isndev/qev), and what
changed in 3.0 is **where its files live, not what they are called**. The 74 exported C symbols keep
libev's own names — `ev_run`, `ev_io_start`, `struct ev_loop` (`qb/src/qb/ev/ev.h:187-188,708,960`) — because the
C API is not reformed, only namespaced by path. What separates an installed qb from an installed
libev is everything that reaches a filesystem: the archive is `libqb-ev.a` here and `libqev.a`
standalone, and the headers sit under `qb/ev/`.

> A `qev_*` symbol prefix was tried during 3.0 and **reverted**, so a program written against libev
> compiles unchanged after one include-path edit. If you read a doc telling you to rename `ev_run` to
> `qev_run`, it predates that decision.
>
> Since then the embedded copy's LINK names did change, and the spelling did not: every function and
> variable `libqb-ev.a` exports links as `qb_` + its libev name (`qb_ev_run`), which `ev.h` gives each
> declaration, so source still writes `ev_run` and it is no macro in C++ (Huly QB-1139, see
> [Using qb alongside a system libev](../7_reference/cmake_dependencies.md#using-qb-alongside-a-system-libev-or-libevent)).

The 2.6.0 spelling of the header was `<ev/ev++.h>`, installed from qb's own `modules/ev/`. It is now
`<qb/ev/ev++.h>`.

**Most consumers need no edit at all.** The C++ namespace is still `ev`
(`qb/src/qb/ev/ev++.h:33`), re-exported as `qb::ev`; qb's watcher types still derive from `ev::io` /
`ev::sig` / `ev::timer`; `EV_READ` / `EV_WRITE` / `EV_MULTIPLICITY` are untouched; and the CMake
dependency is still `qb::ev`, because the target carries `EXPORT_NAME ev` even though it is now
physically named `qev`. One population is affected: anyone who included `<ev/ev++.h>` directly.

```
t_ev.cpp:1:10: fatal error: 'ev/ev++.h' file not found
```

Change the include to `<qb/ev/ev++.h>`. Leave the `ev_*` C calls, `ev::`, `EV_*` and the
libevent-compat `event_*` names exactly as they are.

### 5.6 `std::to_string(uuids::uuid)` is gone

2.6.0 added a `to_string` overload *inside `namespace std`*, next to the legitimate
`std::hash<uuids::uuid>` specialisation. Adding a declaration to `std` is undefined behavior, so 3.0
removed it. Nothing replaced it in `std`; the library's own function was always there.

```
t_uuid.cpp:5:21: error: no matching function for call to 'to_string'
    5 |     std::string s = std::to_string(id);
```

```cpp
// Before                              // After
std::string s = std::to_string(id);    std::string s = uuids::to_string(id);
                                       // or, unqualified — ADL finds it:
                                       std::string s = to_string(id);
```

`uuids::to_string` is at `qb/src/qb/vendor/uuid/include/uuid.h:564-566`, and `qb::uuid` is
`::uuids::uuid` (`qb/src/qb/uuid.h:55`), so the unqualified call resolves by argument-dependent lookup.
`std::hash<uuids::uuid>` is untouched — a `qb::uuid` still works as a map key.

### 5.7 `SO_NOSIGPIPE` is no longer defined on Linux

`qb/io/config.h` used to do `#define SO_NOSIGPIPE MSG_NOSIGNAL` inside its `__linux__` branch: a socket
*option* name bound to a message *flag* value, in a header that ships in the install tree. Linux has no
such option — `setsockopt(SOL_SOCKET, MSG_NOSIGNAL, …)` returns `-1`/`ENOPROTOOPT`. The define is gone
(`qb/src/qb/io/config.h:363`).

Behavior changes on no platform: both of qb's own call sites already guarded with `!defined(__linux__)`,
and qb applies the option at descriptor acquisition where it is real
(`qb/src/qb/io/system/sys__socket.cpp:114-118`). Only code that *named* the macro on Linux breaks:

```
error: 'SO_NOSIGPIPE' undeclared
```

Use `MSG_NOSIGNAL` per send call, which is what every `qb::io::socket` send/recv entry point already
passes. There is nothing to change if you only use qb's socket API.

### 5.8 The unprefixed socket-portability macros are off by default

`qb/io/config.h` no longer defines the bare Winsock-style spellings — `closesocket`, `ioctlsocket`,
`SD_RECEIVE`, `SD_SEND`, `SD_BOTH`, `FD_TO_SOCKET`, `OPEN_FD_FROM_SOCKET` — because a header in an
install tree must not claim names that generic. The `QB_`-prefixed equivalents are always defined.

```cpp
// Before                    // After
closesocket(fd);             QB_CLOSESOCKET(fd);
ioctlsocket(fd, c, &v);      QB_IOCTLSOCKET(fd, c, &v);
shutdown(fd, SD_SEND);       shutdown(fd, QB_SD_SEND);
```

Better still, do not touch a raw descriptor: a `qb::io::socket` closes itself, and
`socket::close(int shut_how = QB_SD_BOTH)` is the member that does it explicitly.

If you need the old spellings back while you port, configure with `-DQB_LEGACY_SOCKET_MACROS`
(`qb/src/qb/io/config.h:561`) — it restores every one of them, and it is meant as a bridge, not a
setting to keep.

### 5.9 qbm-redis: `client_kill()` returns `Reply<long long>`

`client_kill()` was declared `Reply<status>`. Its `skipme` parameter defaults to `true`, so the wrapper
*always* emitted the filter form of `CLIENT KILL`, and that form replies with an integer count —
which a `Reply<status>` cannot decode. Every call, on every argument combination, failed with
`"STRING or ERROR required for status"`. 3.0 changes the return type to `Reply<long long>`, which is
what the command actually returns.

The SFINAE guard on the callback overload moved with the return type, so an existing caller gets a hard
compile error rather than a silent conversion:

```
t_redis.cpp:4:7: error: no matching member function for call to 'client_kill'
    note: candidate template ignored: requirement
    'std::is_invocable_v<(lambda …), qb::redis::Reply<long long> &&>' was not satisfied
```

```cpp
// Before
Reply<status> r = co_await c.client_kill(addr);
if (r.ok()) { /* killed — how many? unknown */ }
c.client_kill([](Reply<status> &&r) { … }, addr);

// After
Reply<long long> r = co_await c.client_kill(addr);
if (r.ok()) { long long killed = r.result(); }
c.client_kill([](Reply<long long> &&r) { … }, addr);
```

The parameter list is unchanged (`addr`, `id`, `type`, `skipme`). See qbm-redis's own CHANGELOG for the
module's full 3.0 list.

### One rename that is *not* a break

qb 3.0 renamed `LOG_DEBUG` / `LOG_VERB` / `LOG_INFO` / `LOG_WARN` / `LOG_CRIT` to `QB_LOG_*`, because
three of the five collide with POSIX `<syslog.h>`. The unprefixed names are still defined, as
`#ifndef`-guarded aliases, so existing code compiles unchanged. The one behavioral difference: if your
translation unit defines `LOG_INFO` before including qb, yours now wins where qb's used to. Prefer the
`QB_LOG_*` spellings in new code.

## Part 6 — From 3.3 to 3.4

Rebuild everything first: qb, its modules and your program. As between any two versions, objects built against the 3.3 headers do not link with 3.4.

Then read the two tables. The first holds what stops your build, with the edit to make. The second holds what compiles and does something else. Each line has its full entry in the CHANGELOG of the repository it names.

### 6.1 What no longer compiles, or no longer configures

| What you wrote | Why | What to write |
|---|---|---|
| `connect<Socket>(uri, cb)` with `cb` a `std::function`, a `mutable` lambda with a capture, or a class that does not copy | a callback `connect()` and `starttls_connect()` keep the callable, where 3.3 kept a reference to yours; a name whose copy may not be the same callable is refused | `std::move(cb)` to hand it over, `std::ref(cb)` to share it: then keep it alive until the answer |
| `static_assert(noexcept(...))`, or a `noexcept` function pointer, on a function listed in [6.2](#62-functions-that-may-now-throw) | they ask for memory, and throw when it is refused | drop the `noexcept` |
| `void (qb::PubSub<E>::*p)(qb::ActorId) = &qb::PubSub<E>::subscribe` | `subscribe()` returns `bool`: whether the subscriber will hear what is published | `bool (qb::PubSub<E>::*p)(qb::ActorId)` |
| `auto &r = *this << x;` on an async UDP object | the expression is the datagram, sent when it ends | `auto &&r = *this << x;`, or no name at all |
| `publish(text, n)` on an async UDP object, `text` a pointer to `char` and `n` a count | it reads as two operands, or as `n` octets of `text` | `publish() << text << n` for the two, `qb::io::transport::udp::publish(text, n)` for the octets |
| `*this << a << b` on an async UDP object, `b` of a type that the object's class has an `operator<<` of its own for | the datagram takes `b`, where 3.3 handed it to that operator | the text that operator writes; or, for a type of yours, the operator beside the type, as a template over its stream |
| a session with a public `inactivity_timer_t` that names a timer none of its public bases is, given to `extractSession()` | `extractSession()` stops the session's timer, and finds it by that name first | name the base that is the timer, or rename the member |
| a second `extern "C"` declaration of `ev_run` or another function of the loop, in a unit that includes qb | the embedded loop links its names as `qb_ev_run`, so another libev may live in the program | remove the declaration, and include `<qb/ev/ev.h>` |
| `task<void>::promise_type::scheduler_` assigned, or read with `auto *`; `cancellable_sleep_awaiter::state` | the first converts to the scheduler, and is no pointer any more; the second is gone | `CoroutineScheduler *s = promise.scheduler_;` |
| `_parked`, `_handle`, `_cancel_id`, `_resumed`, `h` or `cancel_id` of one of qb's awaiters | the members that carried their waits are gone or have another type; no page named them | keep the handle in an awaiter of your own, and end a wait through its `cancellation_token` |
| `auto p = &A::await_suspend` for channel `send()` or `recv()`, HTTP `GET`, PostgreSQL `execute()` or `connect()`, Redis commands or Redis `connect()` | `await_suspend` is a template. For the channel, `GET` and `execute()` it now returns `bool` instead of `void`. For both `connect()` awaiters it already returned `bool`. | Forward the call with `return a.await_suspend(h);`. These awaiters still take `std::coroutine_handle<>`. Ordinary `co_await` is unchanged. |
| Passing `std::coroutine_handle<>` to the awaiter returned by `promise.final_suspend()` | The final awaiters of `task<T>` and `task<void>` require the matching promise handle. | Keep the typed handle, `std::coroutine_handle<typename task<T>::promise_type>`, including for `T = void`. |
| a session, client, server or file class of yours with a `pendingWrite()` or an `out()` and no `write()`, a `pendingRead()` and no `read()`, or a `has_server` of another value | qb calls the member of your class that has the name of one of its operations, and these would answer for half of one | rename the member, or give the one it goes with |
| the same of a QUIC session named `id()`, `connection_id()`, `append()`, `process()` or `dispose()` | qb answers these itself | rename the member |
| a class template of yours on a private or protected client base, given a type that cannot be instantiated | qb finds a base that is not public by a call that completes the type | make the base public |
| `ch.register_select_waiter(state, idx)` on a `qb::io::async::channel`, in an awaiter of yours | the node and the state are the caller's: the channel keeps no share of them | a `channel<T>::select_entry entry` beside the state, `ch.register_select_waiter(entry, *state, idx)`, and `ch.unregister_select_waiter(entry)` before either goes away |
| a function pointer to `pipeline_worker()`, or to `async_stream<T>::backpressure_fill_task()` or `debounce_produce_task()`, declared with the parameters of 3.3 | the last parameter is a type of qb's own; a call compiles as it did | `auto p = ...` |
| `get_state()->callbacks` of a `cancellation_token`, used as a `std::vector` | it is a type of qb's own, no container: its `size()` and its `empty()` tell the callbacks registered, and count no wait of qb's own, such as `cancellable_sleep()` | `on_cancel()` to add a callback, `remove_on_cancel()` to take one away |
| `auto p = &qb::CircuitBreaker::allow`, or the same of its `on_failure()` and `on_abandoned()`, or of `try_acquire()` and `tokens()` of a `qb::rate_limiter` | each has a second form, which takes a `qb::mono_time` | name the type: `bool (qb::CircuitBreaker::*p)(std::uint64_t) noexcept = &qb::CircuitBreaker::allow` |
| a structured binding of `quic::event::connection_closed`, `quic::event::stream_closed` or `qb::io::quic::backend_event` | each has new members at its end: `code_space`; `one_half`; `one_half`, `direction` and `code_space` | name every member |
| a call of `pause_reading()`, `resume_reading()`, `reading_paused()` or `protocol_pass()` in a class on one of qb's streams and on another base that has a function of that name | qb's streams have these four too: the call is ambiguous | `other_base::pause_reading()`, or another name for yours |
| `connect<Socket>(uri, [](auto &&...args) { ... })`, written for one argument | a callback that can take `(Socket &&, std::error_code const &)` is given the error too | `[](Socket &&s) { ... }` |
| a `switch` without `default` on `event::disconnect_reason` or on the `kind` of `qb::io::quic::backend_event`, built with `-Werror` | new values: `handler_error` for the first, `stream_limit_raised` and `peer_stop_sending` for the second | a case for each, or a `default` |
| `report_abandoned_coroutine_frames(count, scheduler)` | it takes the reason too | a `coroutine_abandon_reason` as third argument |
| OpenSSL older than 3.0, LibreSSL, BoringSSL or AWS-LC | qb never compiled with them; the configure now says so | OpenSSL 3.0 or later |
| in a Debug build with `cl` or `clang-cl`, a static C++ library, or a source built outside qb's CMake targets, at Microsoft's default `_ITERATOR_DEBUG_LEVEL` | qb is compiled at level 0, so that an event may hold a `std::vector` by value in Debug too; the linker answers `LNK2038`, qb's headers an `#error` | `_ITERATOR_DEBUG_LEVEL=0` for the whole program: [the three cases](../7_reference/building.md#microsofts-iterator-checks). Release does not change |
| `find_package(qbm-http 3.3)`, or the same of `qbm-pgsql` or `qbm-redis` | an installed module answers for its own minor alone, in 3.3 too; `find_package(qb 3.3)` still finds qb 3.4 | `find_package(qbm-http 3.4)`, or no version |
| `find_package(qb)` beside an OpenSSL of another major than qb's, or a libngtcp2 older than the one qb was built with | the program failed at its link or when it ran; qb now reports itself not found, with the reason | the command that the message gives, or build qb again |

### 6.2 Functions that may now throw

In 3.3 these were `noexcept` and ended the process when an allocation was refused. They throw `std::bad_alloc`. Nothing changes while memory is there. A `noexcept` function of yours that calls one still ends the process at that refusal.

- `qb::crypto`: the functions that return a string, such as `base64::encode()`, `to_hex_string()` and `sha256()`.
- `ssl::socket`: what describes the peer or the session, such as `get_peer_certificate_details()`. `ssl::Context::adopt()` and `share()`, `ssl::listener::init(SSL_CTX *)`.
- `qb::io::uri::decode()` and `encode()`. A `uri` that could not be read for want of memory has `is_valid() == false`.
- `pipe<char>::put(data, size)`, `write(data, size)` and `str()`.
- `CoroutineScheduler()`, `awaiter_base::register_suspended()`, `ActorBuilder::idList()`, the constructors of `async::tcp::acceptor` and of a TCP client that names its `Protocol`.
- `qb::Main`'s constructor and `start()`, which also throw `std::system_error` when a thread is refused. Nothing of your program has run then, and the same engine can start again.
- `registerEvent()`, `registerCallback()`, `watch()` and `build_event()` of an actor, `subscribe()` of an event router, the constructor of `qb::Supervisor`, `qb::metrics::Registry::collect()`. Nothing is registered, and the call can be made again.
- `spawn()`, on an actor, a scope or the scheduler: 3.3 told the refusal in the log alone.
- the `co_await` of an `ask`, of `ask_stream()` and of a `require`, when their answer cannot be kept.
- `qb::dedup_map::contains()`, for another reason: it throws what the hash or the equality of your key throws.

Four functions that judge something no longer answer "refused" when they could not judge. `qb::jwt::verify()`, `crypto::verify_token()` and `crypto::decrypt_with_metadata()` throw `std::bad_alloc`, and `crypto::verify_password()` throws `std::runtime_error`, as `hash_password()` does. Catch it where you answer a login: a full host is not a wrong password.

### 6.3 What compiles and behaves otherwise

| Where | In 3.3 | In 3.4 | What to do |
|---|---|---|---|
| `qb::deadline` built by hand from a date | `at_ns` counted from the Unix epoch | it counts the monotonic clock: a date never expires | `qb::deadline_in(ctx, d)`, or `qb::deadline_at(qb::mono_now() + d)`. Do not send one to another process: send what is left |
| a `qb::CircuitBreaker` or a `qb::rate_limiter` that `ask_guarded()` or `acquire(ctx)` uses, and that you also call yourself with `ctx.time()` | both functions read `ctx.time()`, a date | both read the monotonic clock. With a date beside it, a breaker stays open or lets a call in at once, and a limiter stops refilling or fills at once | give `allow()`, `on_failure()`, `on_abandoned()`, `try_acquire()` and `tokens()` the same clock: they take `qb::mono_now()` as it is |
| the id that `on_cancel()` returns, kept in an `int` | a small number | takes more than 32 bits from the first one: an `int` cuts it, and `remove_on_cancel()` removes nothing | keep it in a `cancellation_token::id_type` |
| `open_bidirectional_stream(id)` or `open_unidirectional_stream(id)` of a QUIC server, `id` a connection it no longer holds | opened the stream on its only connection | throws `std::runtime_error` | use the id that `event::connected` gives, and drop it at `event::connection_closed` |
| a call on a QUIC client with a connection id that is neither 0 nor its connection's | acted on its connection | does nothing; an open throws `std::runtime_error` | 0, or the id that `event::connected` gives |
| `error_code` and `reason_phrase` of `quic::event::connection_closed`, when the peer closed | 0 and a fixed text | the code and the reason that the peer sent | read `code_space` first: it says what the code is a code of |
| an async UDP object that receives a datagram longer than `max_read_buffer_size()` leaves room for, or sends one that the system refuses | ended | goes on: the datagram is dropped and counted | read `transport::udp::dropped_reads()` and `dropped_writes()`, not `on(event::disconnected&&)`; a `read()` or a `write()` you call answers `qb::io::ErrDatagramDropped` |
| `out() << x` refused on a raw `transport::udp`: too long, or no room under `max_write_buffer_size()` | took back that append alone: what preceded it left | drops the whole datagram; `pendingWrite()` is not 0 until the `write()` that reaches its place in the queue, which answers `qb::io::ErrDatagramDropped`. Where the queue has no room to keep that place, no `write()` tells it | go on writing after that answer: one datagram is lost, the socket is not. `dropped_writes()` counts each one, told or not |
| an exception that leaves a handler: `on(message)`, `on(event::timer&)`, `on(Session&)` of a server | ended the process, for most handlers | ends the connection, with `disconnect_reason::handler_error` and a line at `WARN`; a UDP object, an acceptor or a QUIC endpoint goes on | catch it in the handler, and drop the `noexcept` of an `onMessage()` of yours: with it, the process still ends. If something restarts your program when it stops, stop it yourself at that reason |
| a `CoroutineScheduler` that your program owns, destroyed while coroutines wait on it | left them, and their destructors never ran | destroys them | destroy it on its own thread, before that thread's listener and before what the coroutines use, and not from one of them |
| `disconnect()` of a TLS socket | closed without `close_notify` | sends it, unless the socket cannot take it at once: the peer reads a clean end | `quiet_shutdown()` first, for a stream that you cut |
| a TCP session that your program still holds when its server ends | went on | ends with it: its transport is closed, and `on(event::disconnected&&)` is not called | do its last work before the server ends |
| a member of your class that has the name of one of qb's, such as `transport()`, `server()` or `is_connected()` | could answer for qb | qb asks its own: yours is not called | do not count on it to change what qb does; the CHANGELOG lists the names, under `Changed` |
| `%z`, `%Z` and `%s` in `format_utc()` | the time zone of the machine | UTC's | nothing, unless you read them back as local |
| a date that the clock does not hold: past 2262 with libstdc++ | another date | `wall_time::max()`, or `std::nullopt` from `parse_utc()` and `from_iso8601()` | test the `nullopt` |
| `parse_time_of_day("14:30:45.5")` | 5 microseconds past the second | half a second past | remove what corrected it |
| `ev_now()` after `updateTimeout()` or `setTimeout()` | had just been read again | is what the loop read last | `qb::wall_now()` for the time of day |
| the error of a `connect()` that failed before it reached the network: a name with no address, a TLS setup refused | the last error of the thread | its own: `EADDRNOTAVAIL`, `qb::io::ssl::failure_marker` | take it as the second argument of the callback, a `std::error_code const &` |
| `set_max_read_buffer_size(n)`, `n` under 64 KiB | every read was refused, and the connection ended | reads up to `n` | nothing |
| `close()` or `transport().close()` in a handler of an I/O object or of a session | nothing told the object: it stayed connected for itself, and a session stayed in its server | ends the object when that handler returns: `on(event::disconnected&&)` is called once, and the session leaves its server | nothing, unless you ended the object yourself after that call: do it once. Outside a handler, call `disconnect()` |
| `is_open()` of a `tcp::socket` or a `tcp::ssl::socket` whose `connect(endpoint)` or `n_connect(endpoint)` was refused, or ran out of time | `true`: the descriptor that the call had opened was left to you | `false`: the call closes it. One that you had opened before the call, with `init()` or `bind()`, stays open | read the answer of the call, and connect again on the same socket: it opens another descriptor |
| the window of a `qb::batcher` | counted from the first run of its timer | counts from the first item of the batch | nothing: a batch may leave earlier |
| `coroutine_scope::join_any()`, when several tasks have ended | the lowest index among them | the one that ended first | nothing |
| `getTimeout()` of a `with_timeout` given a negative value | that value | zero | test for zero |
| a program your process launches | inherited the sockets of qb and the files of `sys::file` | inherits none | to hand one over: `fcntl(s.native_handle(), F_SETFD, 0)`, or `SetHandleInformation()` on Windows |
| `Context::client().trust("ca.pem")` on Windows | trusted that file alone | trusts the file and what Windows trusts, as on Linux and macOS | for the file alone: `Context::adopt(SSL_CTX_new(TLS_client_method()))`, then `trust()` and `verify()` |
| `configure_mtls(ca)` and `configure_mtls_server_context(ctx, ca)`, without a mode | asked for a client certificate, and served a client that had none | a client certificate is required | to keep it optional, write the mode: `configure_mtls(ca, SSL_VERIFY_PEER)` |
| `md5()`, `sha1()`, `sha256()`, `sha512()` of a string that OpenSSL refuses to digest | returned zeros, or an earlier iteration | an empty string | refuse an empty digest before you compare two |
| `std::hash<qb::uuid>` | hashed the text of the id | hashes its 16 bytes: the values differ, and with them the order of a table keyed by `qb::uuid`, `sessions()` among them | rely on no order there, and neither store nor send a hash |
| `event::disconnected` of a TLS connection that failed, or that the peer cut without `close_notify` | read as a clean end, or carried another error | `error_code` and `message` tell the failure | expect such an error where a health check or plain HTTP reaches a TLS port; `SSL_OP_IGNORE_UNEXPECTED_EOF` reads a cut as a clean end |
| a critical line of a build with `QB_STDOUT_LOGGING` | on the standard output | on the error stream | collect both |
| `std::exit()` called from a coroutine | destroyed every coroutine of the thread | destroys none, and says so on a `WARNING` line | leave the coroutine first, if a destructor must run |
| `on(event::dispose&&)` of a standalone stream object that ended its own connection | `transport()` was half closed | `transport()` is closed: the loop keeps the descriptor until the peer closes, 2 s by default | read the peer in `on(event::disconnected&&)`; `set_linger()` sets that time |
| `*this << x;` twice on an async UDP object, one destination | could leave in one datagram | two datagrams | build one datagram in one expression |
| a datagram to a Unix socket whose queue is full | held back every other datagram until that peer read | dropped and counted, `transport::udp::dropped_writes()` | read more often, or answer from the peer |
| `recv_n()` when the peer ends its stream | a short count, and the last error of the thread, often `EAGAIN` | a short count, and the error 0 | a short count with no error is the end: do not call again |
| `qb::io::async::run()`, a server without actors that runs until `break_parent()` | resumed the coroutines it had woken once it ended, so never while it served; returned at once when nothing but a deferred callback or a coroutine was queued | resumes them at every iteration of the loop, and waits for what a queued callback or coroutine starts | nothing for a server; a call that must not wait is `run(EVRUN_NOWAIT)` |
| `run_once()` with a coroutine ready, or a callback deferred | waited for an event of the loop first, or after | runs it and returns | loop on your own condition, not on a number of calls |
| a callback given to `qb::io::async::defer()` that runs the loop: `run_sync()`, `run_until()`, a module's `await()` | the other deferred callbacks waited for it to return, and what `defer()` delivers with them | the loop it runs calls them: one deferred callback can run inside another | protect what relied on the old order |
| an `EV_ERROR` callback that starts its own `ev_io` watcher again, on a descriptor the backend refuses | the watcher stayed active and silent, except with `poll` and `select` | the callback is called at every pass while the descriptor stays refused | leave the watcher stopped |
| `spawn(f)` with `f` an ordinary function that returns a task | `f` was called at the coroutine's turn | `f` is called inside `spawn()`; the coroutine it returns still starts in the loop | nothing if `f` is itself a coroutine; otherwise expect its own code to run at once, before what follows `spawn()` |
| `Main::addActor()` runs out of memory before `start()` | ended the process | returns an invalid actor id, as for a duplicate service | check `!id.is_valid()` |
| `is_alive()` in the cancellation hook and destructor of an actor added at run time whose `onInit()` fails immediately | `true` | `false` | At startup the same failure stops the engine. The actor still sees `true`. |
| `unregisterSession()` of a QUIC session whose stream has not ended | forgot the session alone: the stream stayed open, and its next data made another session | once nobody holds the session, its stream is reset with code 1, or finished when its FIN had left | call `finish_stream_session()` first, or keep the session |
| `flush_stream_session()` and `finish_stream_session()` of a QUIC endpoint, given a stream id | `true` as soon as the stream had a session | whether the session goes on, and whether this call sent the end of the stream | ask `stream_session()` whether there is one |
| `PubSub::subscribe()` with an id of another core | was added, and dropped later without a word | returns `false` | add a bus on that core |
| `endpoint` of a Unix path too long for an address | `true`, and it named another socket | `false`; `path_too_long()` tells it from an empty one | test the endpoint |
| an event that holds a `std::deque`, a `std::map`, a `std::list`, an unordered container or a `std::function` by value | the pages allowed it | unchanged in the code, and wrong with one standard library or another | hold it behind a smart pointer: [the table](../4_qb_core/messaging.md#payloads-must-be-trivially-relocatable-not-merely-copyable) |
| a C++ DLL compiled in Debug at Microsoft's default `_ITERATOR_DEBUG_LEVEL`, whose functions take or return standard containers | laid them out as your program did | lays them out otherwise, and nothing tells: memory is corrupted | compile the DLL with `_ITERATOR_DEBUG_LEVEL=0` |
| in a Debug build with `cl` or `clang-cl`, an iterator used after its container changed | stopped on an assertion | is not detected; an index out of range still is | `-DQB_ENABLE_MSVC_ITERATOR_DEBUG=ON` keeps Microsoft's checks, and then no event may hold a container by value |

### 6.4 The modules

Callbacks given by name are copied in the three modules, where some calls kept a reference: `std::ref(cb)` shares yours, to be kept alive until its last call. Only calls that already copied in 3.3 still take a name of any class that can be copied. The others refuse, at compile time, a name whose copy may not be the same callback. For a `std::function`, a `mutable` lambda with a capture, another object with a state and a call operator that is not const, or a class that cannot be copied, write `std::move(cb)`, which hands it over, or `std::ref(cb)`. For a polymorphic class that is not `final`, a CRTP base, or a class that shares itself (`std::enable_shared_from_this`), write `std::ref(cb)`. The message says which of the two fits. The rest is in the CHANGELOG of each module, under `Changed`.

**qbm-pgsql**

- What follows the `]` of a connection string is read, where 3.3 ignored it. With `?ssl_verify=full`, the certificate of the server is verified, and `tcp::database` or a Unix socket refuses the string: use `tcp::ssl::database`. To connect as 3.3 did, take the parameter out. An `=` in the user or the password is sent as you wrote it, where it was dropped.
- Connection strings now reject a `?` in the host, port or database. A `?` in the user or password stays literal. The host and database also reject `=`. Include `[database]` and write IPv6 addresses without brackets, as in `tcp://user:password@::1:5432[database]`. After `]` only a parameter list such as `?ssl_verify=full` is allowed. The names are `channel_binding`, `require_auth` and `ssl_verify`. See `error()` and the module's `readme/connection.md`.
- `connect()` given a string or options, on a connection that is ready, answers `true` only if the session was made under the same options, the alias aside. Under others it answers `false` and keeps the session, where 3.3 answered `true`: `disconnect()` first.
- A server that offers `SCRAM-SHA-256-PLUS` on a connection without TLS is refused, as `libpq` refuses it: most often a proxy that ends TLS itself. 3.3 logged in with `SCRAM-SHA-256`. Connect over TLS up to the server.
- The start-up is judged as `libpq` judges it: a `NegotiateProtocolVersion` that names something the program did not ask for, or a message out of its place, fails the attempt, where 3.3 went on. An option you set with `set_startup_option()` and a `_pq_.` name may be declined: the session goes on without it, and the log warns.
- `error::field_type_mismatch` is an `error::client_error`, where it was a `db_error` alone: put its `catch` before the one of `client_error`.
- A structured binding of `connection_options` or of `stats()` names the new members at its end.
- `qb::pg::detail::message_tag` is an `int` with every compiler, where g++ and clang had made it an `unsigned int`: write `static_cast<unsigned>(msg.tag())` in place of `unsigned{msg.tag()}`.
- `result()` of a temporary reply is the value itself: a non-const reference bound to it no longer compiles. Name the reply first.
- A binary column is read as the types that hold its values, else `error::field_type_mismatch`. Write `sum(n)::bigint` where you read a `sum(bigint)` as an `int64_t`.
- A number read from a text column is the whole text, blanks around it aside: `12.75` read as an `int`, or a street address, throws `error::client_error`, where it gave the number the text began with. Every column of `execute(sql)` with no argument comes as text. Convert in the SQL: `trunc(price)::int`.
- A date, a time, a `bool`, a `uuid`, a `bytea` or a `numeric` that the type you ask for does not hold, `infinity` among them, throws `error::client_error`, where it gave a default or another value. A `time` is read as a `qb::time_of_day` and a `timetz` as a `qb::time_of_day_tz`, neither as the other: cast it in the query.
- `results.json()` of a prepared statement writes intervals, `timetz`, fractions and arrays as PostgreSQL does: `1 day`, `+02`, `.5`, `{apple,banana}`, where it wrote `1 day 00:00:00`, `+02:00`, `.500000`, `{"apple","banana"}`. An array of several dimensions is written, where it threw.
- A `connect()` kept in a variable answers, at each `co_await`, of the connection as it is then, and dials with the options it was given.
- A failed query is read with `r.error()`: the member `_err` is empty where there is no error, and `r._err.code` no longer compiles. A `COMMIT` of a failed transaction answers its error (`25P02`), where it answered ok.
- `connect(dsn)` answers `false` for a string it cannot read, where it threw; `connection_options::parse()` still throws. `connect_timeout` bounds the whole attempt, transport and handshake together, where each had it: raise it if a slow network needs more.
- What an error callback throws no longer leaves `disconnect()`: handle it in the callback.
- `query_stream()` whose rows all came answers an error, `34000`, when another statement of the connection rolled its block back before its end.
- A statement that waits in a block that failed has its error callback called, with a `client_error` that starts `not sent`; 3.3 called nothing.
- A float in `results.json()`, in a text parameter or in an array is written as PostgreSQL writes it: `100000`, where it was `1e+05`.
- After `disconnect()`, `error()` reads `database disconnected by client`.
- A reconnection run ends when the server asks for an authentication method that the module does not have, such as GSSAPI, where it tried again. A refused login ends it, as before.

**qbm-redis**

- A structured binding of `stats()` names `redirects` and `oneway` at its end.
- For adapters that call Redis awaiters directly, see the `await_suspend` changes in [6.1](#61-what-no-longer-compiles-or-no-longer-configures). The `connect()` awaiter also needs a non-const object for `await_resume()`.
- A temporary reply returns `error()`, `result()` and `value()` by value. A non-const temporary also returns `raw()` and `attributes()` by value. On a const temporary those last two calls are deleted. Name the reply first to borrow its metadata.
- `exec<pipeline_result>()` answers `ok()` for a transaction the server committed, one command of it failed or not: test each summary.
- `connect()` on a client that is ready answers `true`, where it answered `false`. Given another address, it answers `false`: `disconnect()` first. The connect timeout bounds the whole attempt here too.
- A failure text that starts `"reconnection attempts exhausted"` says more after those words.
- `connect(uri)` sets `uri()` when its attempt begins, and no longer at the call. Kept in a variable, it dials its address at each `co_await`, and answers of the client as it is then.
- `on_connected()`, `on_message()` and the other functions that set a hook throw `std::bad_alloc` when they cannot keep it, and are no longer `noexcept`: the hook set before stays.
- `state()` of a parser says `PARSING_LENGTH`, `PARSING_BULK` and the like, or `COMPLETE`, where it said `READY` or `FAULT` alone: ask `is_parsing()` and `has_error()`.
- `has_complete_value()` answers `true` for an error too, until `parse()` has returned it: read what `parse()` returns, and call `reset()` after an error.
- The input buffer of a parser is one block: `readable_span_second()` is always empty. A reply that needs 512 MiB or more there is refused with `BUFFER_OVERFLOW`.
- `value()` and `->` of an `AsyncResult` that failed throw `std::logic_error`: catch it in place of `std::bad_expected_access<std::string>`. A `std::string` given to its constructor is a failure for every `T` but `std::string`.
- A command is not sent again by a retry while a `multi()` is open.

**qbm-http, what stops a build**

- A structured binding of `event::disconnected`, `ws::CloseResult`, `RedirectOptions`, `Http2GoAwayEvent` or `Http2StreamErrorEvent`, of the `RequestContext` of a client, or of the `BatchRequestContext` of an HTTP/2 or HTTP/3 client, names every member.
- A `switch` on `PushPromiseFailureReason` that names every case has one more, `PEER_HEADER_LIST_SIZE_EXCEEDED`.
- `HeaderValidator::validate_request_pseudo_headers()` is gone, and so is `detail::lower_header_name()`: the names of a message's headers are lowercase already.
- `Http2ServerStream` no longer has `method`, `request_uri`, `decoded_header_fields`, `last_received_header_block_fragment`, `last_received_frame_header` and `application_tracking_id`: read `assembled_request.method()` and `assembled_request.uri()`. `send_continuation_frames()` of an HTTP/2 protocol is private: `send_headers_with_continuation()` sends the whole block.
- `qbm::llhttp` is no longer installed: the parser is inside qbm-http. A program that declares `http_execute()` itself includes `<qbm/http/vendor/llhttp.h>` instead.
- An HTTP/1.1 or HTTP/2 server session of yours that declares an `inactivity_timer_t` no longer compiles: rename it.
- The functions that ask for memory, the non-const `Body::raw()` and `Body::try_as()` among them, are no longer `noexcept`: drop the word from an assertion or a function pointer of yours that names one.
- With `QB_STDOUT_LOGGING` and no `QB_WITH_LOGGING`, a `LOG_HTTP_*` macro is a statement, no longer an expression: put it on a line of its own.

**qbm-http, a client**

- On HTTP/1.1, `set_request_timeout()` covers a request from its push to its answer, the wait behind other requests included; 3.3 gave the whole time to that wait, and again to the answer. Under 1 s, a request that waits 0.7 s and is answered 0.7 s after it was sent got its answer: it now fails with `504`, or with `408` if its time ends before it is sent. Where requests queue, raise the timeout, to 2 s in this example.
- On the three clients, a request keeps the timeout in force when it is pushed; in 3.3 a later `set_request_timeout()` could still change it. Set it before the push. A coroutine pushes at its first `co_await`.
- A request with a field that cannot be sent, such as one with a line feed in its value, is answered `400` with the name of the field, and nothing is sent. The HTTP/2 client dropped the field and sent the rest, and the HTTP/3 client answered `503`. Clean the fields that you forward.
- An HTTP/3 request that carries a connection-specific field, such as `connection: keep-alive`, or a `content-length` that its body contradicts, is sent without that field, the length of its body written: 3.3 answered `503`. If that answer told you of a truncated body, compare the lengths before the push.
- A response the client made itself says why in `Response::failure`, and no longer in its text alone.
- A body that only the end of the connection delimits fails over TLS without `close_notify`: `set_ignore_tls_truncation(true)` accepts it.
- An HTTP/2 or HTTP/3 request past the server's stream limit waits, where it failed.
- `disconnect()` called from a callback gives its answers on the next turn of the loop, and the client keeps a copy of a callback given by name. A push that a client of `make_client()` refuses under one of its callbacks is answered on that turn too, where it was inside the push. What a callback throws is logged, and no longer leaves `disconnect()`.
- `Body::try_as()` answers without a value where the body does not decode.
- `connect(cb)` of an HTTP/3 client that is closing answers `true` and connects after the close, where it answered `false`.
- An HTTP/1.1 client destroyed while a `connect(cb)` waits calls `cb` with `false`, where it called nothing: what `cb` captured must live as long as the client.
- A response of an HTTP/1.1 client whose `Content-Encoding` cannot be decoded is `502`, where it was `400`.
- A `101` ends the connection of the persistent HTTP/1.1 client. One to a protocol that the request did not offer is `502`: name in its `Upgrade` each protocol you accept.
- `push_requests({}, nullptr)` of the HTTP/1.1 client answers `true`, where it answered `false`.
- `close_async()` of a WebSocket, when the peer closes first, completes once this side's Close has left.

**qbm-http, a server**

- `GET //host/path` has the path `//host/path`, which the router serves as `/host/path`; 3.3 read `host` as the host and `/path` as the path. Read the host in the `Host` field. Put a guard on the route group, not on the text of `path()`, and collapse the leading slashes before you build a file path or a `Location`.
- A chunk of a request is judged by the size it declares, before a byte of it is read; 3.3 compared `max_chunk_size` with each piece it read, 64 KiB at most, and so refused none. By default a chunk has no limit of its own: one that declares more than the body may still take, `max_body_size`, 100 MiB by default, is answered `413`. A `max_chunk_size` that you set with `set_request_limits()` now holds: a qb 3.3 client sends a chunked body as one chunk, so raise it, or leave it at 0, for such clients.
- `parse_cookies()` leaves out a name without `=`, where it gave a cookie with no value, and leaves out a malformed pair alone, where the others went with it. It takes double quotes off a value, and keeps single quotes and backslashes as they are. `parse_cookie_pairs()` gives every pair, a name that comes twice included. `parse_cookies(header, false)` and `Request::parse_cookie_header()` throw `std::runtime_error` for a header over 16 KiB alone, where a malformed pair threw too: do not count on that exception to refuse a request.
- `Connection: close` wins over `keep-alive` and over `session::keep_alive(true)`. An HTTP/1.0 request with a `Transfer-Encoding` is served, then its connection closes: a client that wants to keep it sends a `Content-Length`.
- A field of a response whose value starts or ends with a space or a tab is refused on HTTP/2 and HTTP/3, and the stream is reset: trim the value.
- A request with no `Host`, or two, is answered `400`, and so is any malformed one, where the connection closed without an answer. `CONNECT` is refused on HTTP/2 and HTTP/3.
- An HTTP/1.1 request is cancelled with its connection, whichever side ended it: 3.3 cancelled it when the peer did, and HTTP/2 and HTTP/3 in every case.
- An HTTP/2 handler that writes nothing for the session's inactivity timeout, 60 s by default, has its stream reset: write a heartbeat, or raise it.
- An HTTP/3 server resets, as HTTP/2 does, a request whose body brings nothing for 10 s, and a response of which its client takes nothing for 30 s.
- A static file over 1 MiB is streamed: `with_stream_threshold()` sets the size.
- A request line with no version, or with `HTTP/2.0`, is answered `505`, where it was served.
- An HTTP/3 request whose fields pass 1 MiB is answered `431`.
- A response that the HTTP/2 server refuses for what it holds resets its stream with `INTERNAL_ERROR`, where it was `PROTOCOL_ERROR`, or `ENHANCE_YOUR_CALM` for a body too large.
- An HTTP/2 connection holds 128 pushed streams at most. At that number `send_push_promise()` answers `PEER_CONCURRENCY_LIMIT_REACHED`: answer some, then promise the rest.
- The `500` of a handler that threw no longer carries the body it had begun, nor the fields that describe a body.
- A request whose cookies there is no memory for is answered `503`, where it was served with none.
- With `trust_forwarded_headers()`, the rate limiter reads one header, `X-Forwarded-For`. 3.3 read `CF-Connecting-IP`, then `True-Client-IP`, before it: behind the network that writes one of them, add `forwarded_header("CF-Connecting-IP")`. Behind several proxies, tell how many: `trusted_hops(2)`. Without `trust_forwarded_headers()` no header is read, over HTTP/3 either, where 3.3 read one. An IPv6 client is counted by its /64: `ipv6_prefix(128)` counts each address.

## See also

- [Getting started](./getting_started.md) — install qb and build your first actor program.
- [The actor model](../2_core_concepts/actor_model.md) — isolation, the event loop, and one-at-a-time handler execution.
- [Inter-actor messaging](../4_qb_core/messaging.md) — `push`, `send`, `to`, `reply`, `forward`, and `broadcast`.
- [The threading model](../2_core_concepts/threading_model.md) — how `CoreId`s map to worker threads and how cross-core delivery works.
- [Asynchronous operations inside actors](../5_core_io_integration/async_in_actors.md) — offloading blocking work without stalling the loop.
- [Time vocabulary](../0_foundations/time.md) — the canonical definition of `qb::duration`, `qb::mono_time`, and `qb::wall_time`.
- [Error handling](./error_handling.md) — supervision and failure propagation across actors.
