<!-- Verified-against: qb 3.3.0 (C++20 default, C++23 supported). Source of truth: the headers and sources under qb/src. -->
# qb — concepts for writing correct code

This file teaches an LLM the mental model and rules needed to emit **compilable, correct** qb code.
It is not a tutorial. Prefer the verified signatures and invariants below over anything remembered.
qb is a **C++20-first** actor framework with optional C++23 support: share-nothing actors + non-blocking async I/O (libev) + native
C++20 coroutines. Two libraries: **`qb-io`** (runtime: event loop, sockets, protocols, coroutines,
time/crypto/compression) and **`qb-core`** (actor engine on top of `qb-io`). `qb-io` is usable
standalone.

<!-- llms-txt:lead -->
> qb — the qb Actor Framework, **QBAF** — is a C++20-first (optional C++23) actor framework
> for concurrent and distributed C++: share-nothing actors over a non-blocking asynchronous
> I/O runtime with native C++20 coroutines. Two libraries compose — **qb-io** (event loop, TCP/UDP/TLS/QUIC transports,
> protocols, coroutines, time, crypto, compression) and **qb-core** (the actor engine on top
> of it); qb-io is usable standalone. Optional **qbm** modules add HTTP/1.1·2·3 + WebSocket,
> PostgreSQL and Redis. Apache-2.0, CMake ≥ 3.24, Linux · macOS · Windows, x86-64 · ARM64.

Six rules decide whether generated qb code is correct; everything else is detail.

1. **Time is `std::chrono`.** Every timeout / TTL / interval / delay / latency is a
   `qb::duration` (= `std::chrono::nanoseconds`). It accepts integer durations with whole nanoseconds per tick
   and rejects bare integers at compile time. `qb::mono_time` is the steady clock,
   `qb::wall_time` the system clock, and subtracting one from the other does not compile.
   Never emit `qb::Timestamp`, `qb::Duration`, `qb::TimePoint`, `to_timestamp(`,
   `to_time_point(` or the header `<qb/system/timestamp.h>`: 3.0 removed all six.
2. **Actors share nothing.** An actor is thread-affine to one `VirtualCore`, processes one
   event at a time, and talks only by events — no mutexes, no shared mutable state, and no
   actor ever constructed outside a worker thread (use `Main::core(i).addActor<T>(...)`,
   `addActor<T>(core, ...)` or `addRefActor<T>(...)`).
3. **`push` / `send` / `broadcast` are `noexcept`.** A throwing event constructor, or an OOM
   growing the pipe, calls `std::terminate()`. Events are relocated with raw `memcpy`, so no
   member may point into its own storage: a by-value `std::string` is never a valid event
   member — use `qb::string<N>` or box it behind a smart pointer. `send<T>()` is unordered.
   Only `qb::EventQOS0` events must be trivially destructible. `push<T>()` is ordered. `reply()` and
   `forward()` are eager and unordered like `send`; `push_reply()` / `push_forward()` are the
   same answers with `push`'s FIFO.
4. **A coroutine captures by value before its first `co_await`.** The actor can be destroyed
   while the coroutine is suspended, so after any suspension the only legal channel back is
   the context (`ctx.push_to<E>(...)`, `ctx.id()`, `ctx.time()`). Prefer `Actor::spawn(...)`
   — bound to the actor's cancellation scope — over `Actor::spawn_detached(...)`, and pass
   the lambda **without** a trailing `()`, which would destroy its closure before the
   coroutine starts.
5. **Register every event you handle.** `registerEvent<T>(*this)` inside `onInit()`, which is
   itself a coroutine returning `qb::io::async::task<bool>`; `co_return false` or a throw
   fails creation and yields an invalid `ActorId`.
6. **A throwing event handler stops its whole `VirtualCore`.** This includes overrides of
   default events and handlers called during activation replay or death-watch delivery.
   After `join()`, check `Main::hasError()`; other cores may continue. The faulting event
   and events already removed from the same receive batch are disposed on that core.
<!-- /llms-txt:lead -->

## Mental model

**Actor** — an isolated object (derives `qb::Actor`) with a unique `qb::ActorId`. It owns private
state, communicates **only** by sending events, and processes its mailbox **one event at a time** on a
single worker thread. No mutexes: thread-safety comes from isolation, not locks.

**VirtualCore** — a worker thread (`std::jthread`) that owns a set of actors and runs one event loop
dispatching their events, callbacks, async I/O, and inter-core message flushing. An actor is strictly
**thread-affine** and stays on one core. Each pass handles signals, runs one I/O turn if needed,
pumps pending activations, flushes outgoing pipes, then drains the same-core queue and the mailbox
in that order. The core skips ticks if actors await removal. It reaps killed actors before idling.

**Main (`qb::Main`, alias `qb::engine`)** — the top-level controller. Configure cores/actors **before**
`start()`, then `start()`/`join()`. Spawns one VirtualCore thread per used core. Inter-core messaging
uses MPSC ring buffers. Pushes from one actor to the same destination keep their order.
An eager `send` can overtake a push.

**Event (`qb::Event`)** — the only inter-actor message. Subclass it, add data members, register a
handler in `onInit()`, implement `on(const EventType&)`. Sending is non-blocking.

**Async I/O (`qb-io`)** — non-blocking event loop (`qb::io::async::listener`), thread-local via
`listener::current`. Network/timer/file readiness dispatches to `on(...)` handlers. In `qb-core` the
VirtualCore drives the loop automatically; standalone you call `qb::io::async::init()` then `run(...)`.

**Coroutines** — native C++20 `co_await`, strictly **single-thread cooperative** per scheduler. Inside
an actor you spawn them via `Actor::spawn(...)`, which binds them to the actor's cancellation scope so
a killed actor cannot leave one parked; `Actor::spawn_detached(...)` is the low-level form that
deliberately outlives the actor. Either way the coroutine MUST NOT touch actor members after a
`co_await` (the actor may have been destroyed) — capture by value and talk back only via the context
(`qb::ScopedCoroContext` for `spawn`, `qb::CoroContext` for `spawn_detached`).

## Actor identity and admission

`qb::ActorId` is one 64-bit numeric value: `[generation:32 | core:8 | slot:24]`.
`qb::CoreId` stays `uint16_t` in configuration, with encoded cores 0..255; validate before narrowing.
`qb::ActorSlotId` is `uint32_t`, holding ordinary slots `1..0xFEFFFF` (16,711,679 positions per
core before reservations, retirement and resource limits). `qb::ServiceId` remains the 16-bit tag
index: tags `1..65534` encode as `0xFF0000 | tag`. The zero-tag slot is invalid; slot `0xFFFFFF`
with generation zero is broadcast. Ordinary instances and actual service instances always have
nonzero generation. Slot release advances it; exhaustion retires rather than wraps.

Use `ActorId::from_raw` / `raw64()` for the checked full-width numeric codec, and `from_parts`,
`ordinary`, `service_address` or `service_instance` for named construction. `slot()` / `sid()`
return the full 24-bit slot in a 32-bit type; `service_tag()` is for service IDs. The old 32-bit
constructor/conversion is removed. Equality/hash retain generation, core and slot. This is a
source/ABI change: rebuild consumer TUs, libraries, modules and plugins consistently; numeric
IDs are not persistent addresses or a distributed node identity.

`getServiceId<Tag>(core)` yields a logical generation-zero address, distinct from `Actor::id()`
or a service-admission handle's exact instance. Logical event destinations bind to the current
service once on receipt, before activation/stashing; handlers see its captured instance ID.
A stale instance event or handle cannot reach the replacement within one engine run. `getService<T>()`
remains same-core and phase-blind. Watches may use either the exact instance or the logical service
address; a logical watch is tied to the instance present when registration reaches its core and
reports the original requested address. Activation waits use instance IDs.

Both initial factories and dynamic admissions reserve identity/storage before invoking the user
allocator/constructor. Factories bind their promised IDs explicitly; nested child creation cannot
consume another promise. Failed reservations/constructors are released with generation advancement.
The initializer moves its pool to the core at startup and receives the generation metadata back only
after terminal actor/frame/pipe cleanup. Storage has separate ordinary-slot and service-tag banks,
so one service does not allocate an actor row at its encoded 24-bit offset. The owning registry grows
geometrically, while fresh metadata rows are constructed only for issued slots. Ordinary free links
carry the next complete incarnation. Private admission carries the exact reservation owned by its
caller; public pool transitions still validate supplied identities. Metadata is reacquired after user
init and destruction, and a retiring slot cannot be reused during the destructor. No dispatch allocation
is needed for registry lookup. The identity guarantee is within an engine run; it does not supply a
process/engine namespace. Normal `join()` does not make a successfully started `Main` configurable
or restartable: `_is_running` remains set, `core()` rejects configuration and `start()` returns.
Source: `src/qb/core/ActorId.h` (`ActorId`), `src/qb/core/Main.h` (`CoreInitializer::addActor`),
`src/qb/core/Main.cpp` (`Main::start_thread`, `Main::start`, `Main::join`, `Main::core`),
`src/qb/core/VirtualCore.h` (`addReferencedActor`, `__actor_slot__`),
`src/qb/core/VirtualCore.cpp` (`__install_id_pool__`, `__prepare_actor_slot__`, `__receive_events__`,
`removeActor`, `ActorIdPool::reserve_ordinary`, `ActorIdPool::release`).

<!-- src: src/qb/core/ActorId.h:414-420,435-478,479-542,704-710; src/qb/core/detail/actor_id_pool.h:41-90; src/qb/core/VirtualCore.cpp:2652-2668 -->

## Core APIs (verified signatures)

### Actor

```cpp
#include <qb/actor.h>

class MyActor : public qb::Actor {
public:
    qb::io::async::task<bool> onInit() override {              // runs once, after ID assignment, before any event
        registerEvent<MyEvent>(*this);    // REQUIRED: subscribe to every event you handle
        co_return true;                      // false aborts creation -> id().is_valid()==false
    }
    void on(const MyEvent &e) { /* read-only handler */ }
    void on(MyEvent &e) { reply(e); }     // non-const handler: needed for reply()/forward()
};
```

Key members (all called from inside the actor): `id()`, `getIndex()`, `is_alive()`, `kill()`,
`time()`, `registerEvent<T>(*this)` / `unregisterEvent<T>(*this)`,
`push<T>(dest, args...)`, `send<T>(dest, args...)`, `broadcast<T>(args...)`, `reply(e)`,
`forward(dest, e)`, `to(dest).push<T>(...)` (EventBuilder), `getPipe(dest)`,
`addRefActor<T>(args...)`, `addRefHandle<T>(args...)`, `getService<T>()`, `require<T>()`,
`is<T>(event)`, `spawn(...)` / `spawn_detached(...)`, `context()`, `resolve_ask(e)`, `resolve_require(e)`,
`has_active_coroutines()`.

Lifecycle: by default every actor auto-subscribes to `KillEvent`, `SignalEvent`,
`UnregisterCallbackEvent`, `PingEvent`, `RequireEvent` (the last routes `co_await qb::ping`/`require`
replies). For custom cleanup, in `onInit()` register your own handlers for both `KillEvent` and `SignalEvent`.
Call the same cleanup member and then `kill()` for a peer's `KillEvent` or a `SignalEvent` carrying
SIGINT or SIGTERM. `Main::stop()` requests SIGINT. The virtual destructor runs later under VirtualCore control (RAII members
clean up there). To opt out of the five default subscriptions construct with the `qb::no_default_events`
tag — then you must register at least `SignalEvent` yourself in `onInit()`: `Main::stop()` and
SIGINT/SIGTERM reach an actor only as a `SignalEvent`, and the engine never sends a `KillEvent`, so
registering just that one leaves the actor unstoppable and `Main::join()` hanging forever.
Write signal handling against SIGINT/SIGTERM only, on every platform: on Windows the engine's
console-control bridge delivers CTRL_BREAK and CTRL_CLOSE as SIGTERM (the CRT raises them as
SIGBREAK; `install_default_signals()` translates), so cross-platform actor code needs no `#ifdef`.
`start()` reads the process's signal counts and installs those handlers BEFORE it launches a core: a signal raised
while the engine starts -- from an `onInit()` -- already stops it (until 3.3 it met the process's previous
disposition, by default its end; Huly QB-1070), and each core delivers every signal raised after its engine's
`start()` once and none before. The counts are process-wide and never reset, so starting a second engine while one
runs neither erases nor replays the running one's signals (Huly QB-364). `Main::stop()` is static: it stops them all.

### Events

```cpp
#include <qb/event.h>

struct MyEvent : qb::Event {
    int code{};
    qb::string<64> name;                  // fixed-capacity string: ABI-safe in events
    std::shared_ptr<Payload> big;         // large/non-trivial data -> pass via smart pointer
    MyEvent(int c, const char *n) : code(c), name(n) {}
};
```

Rules: PODs and `qb::string<N>` are fine as direct members. Large/owning data goes through
`std::shared_ptr`/`std::unique_ptr`. **A by-value `std::string` is never a valid event member, on
any path** — the runtime relocates events with raw `memcpy` (`reply`/`forward` byte-recycle it, a
cross-core hop copies it twice) and a
*short* `std::string` points into its own inline buffer on libstdc++, so it dangles after the move;
libc++ recomputes `data()` from `this`, which is why this corrupts on Linux and passes every macOS
test. Use `qb::string<N>` or box it. Prefer trivially destructible events for `send<T>()`.
The compiler requires this for `qb::EventQOS0` subclasses on every enqueue path, including `push<T>()`.
`push` = ordered, returns the event by mutable reference for
in-place population — that reference lives until the handler that obtained it **returns** (the
pipe is segmented and never moves a queued event; further pushes are fine, a `co_await` or a
member is not);
`send` = unordered fire-and-forget. `qb::EventQOS0` is the droppable-under-backpressure
variant, and the ONLY distinct QoS type — `EventQOS1`/`EventQOS2` are both `using … = Event`, so
QoS is a drop policy, not a priority. A QoS-0 event is dropped WITHOUT being disposed, so its
payload must be trivially destructible; that is a `static_assert` at every enqueue sink, and it is
the real content of the "send takes trivially destructible events" rule.

The occupied event header is 24 bytes with two complete 64-bit ActorIds; the base remains cache-line
aligned. On the observed arm64 layout with 64-byte buckets, a plain byte-array payload of 40 bytes
fits one bucket and 41 uses two. Alignment and other bases/members change this boundary: check the
actual event type. The 16-byte chunks used by `detail::event_wire` are copy chunks, not the occupied
header size. No single-store rewrite or performance gain is implied. Source: `src/qb/core/Event.h`
(`Event`, `detail::event_wire`), `tests/core/unit/core/event-header.cpp` (payload-boundary assertions).

### Engine

```cpp
#include <qb/main.h>
#include <qb/actor.h>

struct MyActor : qb::Actor {
    qb::io::async::task<bool> onInit() override {
        co_return true;
    }
};

int main() {
    qb::Main engine;
    engine.core(0).setLatency(qb::duration::zero());  // 0 = busy-spin (lowest latency, 100% CPU)
    engine.addActor<MyActor>(0);
    engine.core(0).setAffinity({2, 3});        // pin VirtualCore 0 to CPUs 2,3 (best-effort)
    engine.start();                            // async=true (default): returns when cores ready
    qb::Main::stop();
    engine.join();                             // block until all actors stop
    if (engine.hasError()) return 1;           // surfaces VirtualCore failures post-join
}
```

`start(false)` makes the calling thread the last worker and normally blocks until that worker stops; the
thread's affinity, which its core pinned, is put back when it returns (3.3, Huly QB-1083).
`Main::core(idx)` throws once the engine is running, and `std::range_error` for `idx >= qb::MaxCores`
(256). `core(i)` registers core `i`. A core started with **0 actors fails startup** (`Error::NoActor`). `setLatency` takes a
`qb::duration`: `qb::duration::zero()` = busy-spin (an idle pass still makes one ordered read of the CPU counter, `lfence; rdtsc`: that read paces the poll of the peer rings); `>0` parks up to that span, a second at most per park (3.4, Huly QB-1227: `Main::stop()` wakes no parked core, so it lands within that second), when idle — after
polling for `setIdleSpin` (default 50 µs) since its last activity, so a prompt reply is still picked
up on the lock-free path. WHERE it parks depends on what the core owns: with active qb-io watchers
(sockets, timers, `async::callback`) it parks inside its event loop, so io readiness and io timers wake
it at poll latency and a callback armed on it fires at its delay — `latency` only caps the park (the wait is as fine as the backend: nanoseconds under kqueue and under epoll on Linux ≥ 5.11 via `epoll_pwait2`, whole milliseconds under io_uring and Windows' wepoll, where a sub-millisecond timer or `latency` is met at the millisecond); with
no io watchers it parks on its mailbox condition variable and wakes for a producer's event or the
timeout. Either park ends the moment another core enqueues an event to it.

**What is refused memory says so where it is asked (3.4, Huly QB-1306).** `Main()` and `start()` throw `std::bad_alloc`; a
`start()` that threw has called no factory and can be called again on the same engine. `CoreInitializer::addActor()` answers an
invalid id, its service and its place free again. `registerEvent`, `registerCallback`, `watch`, `build_event`, `spawn` and the
start of an `ask` throw, with nothing registered, watched, started or sent; the `co_await` of an answer there is no memory to
keep throws too. What a core does by itself has nobody to throw to: a death notice is sent again a millisecond later, an event
an activating actor's stash cannot take is a `stash_overflow`. **The send path keeps its rule: `push`, `send` and `broadcast`
are `noexcept`, and a pipe that cannot grow ends the program.**

**An engine's memory follows its traffic.** Each core's mailbox (`qb::lockfree::mpsc::block_ringbuffer`) has one 64
KiB ring per core of the engine, every one constructed in `start()` without its slot array (3.3, Huly QB-203) — its
lock and index lines, a page — and a ring's slot pages are written as events land, while a core's outbound pipe
allocates nothing before its first push. Before its first event an engine holds a 64 KiB receive buffer per core, its
loops, and a page per pair of cores (an idle 64-core engine: 22 MiB in all; a kernel whose transparent huge pages are
`always` may back each page with a 2 MiB one) — where through 3.2 every mailbox held a written ring per core from
`start()` (1 GiB at 128 cores). The mailbox builds every ring because a consumer that skips empty slots polls its live
rings harder (a chain of eight cores ran 9 % slower). On Windows a mailbox's block is reserved: the ring headers are
what is committed at rest (18 MiB at 64 cores, with 271 MB of address space reserved), and the first send between two
cores commits that ring's slots; a refused commit terminates the process, the cross-core send path being `noexcept`. A
full mesh is still quadratic: the pages of a ring per pair that talked, `N × (N − 1)`. `qb/system/lockfree/mpsc.h` has
the mechanism.

**A core is placed in the CPUs the process was given (3.3, Huly QB-1081).** Without `setAffinity`, core `i`
is pinned to the `i`-th CPU of the mask its thread inherits — Linux: the mask of the thread that calls
`start()` (a `taskset`, a cgroup cpuset), which every core thread starts with; Windows: the process mask
(`start /affinity`, a job object) — and a core past the mask's end is not pinned. An explicit set keeps its
CPUs inside that mask, leaves the others out with a log warning, and pins nothing when none is inside: a
program never widens its deployment's restriction. On an unrestricted host core `i` is still CPU `i`; through
3.2 it was CPU `i` whatever the mask (out of a `taskset` on Linux, a refused pin on Windows). macOS has no mask:
core `i` asks for tag `i`, as before. `start()` warns on stderr and in the log when more cores run at latency 0
than the process can run at once — the inherited mask and, on Linux, the tightest cgroup v2 `cpu.max` quota
(Huly QB-1082): such cores never yield their CPU, so they preempt one another and a hop between two of them
waits for a time slice (0.89 ms with one CPU short, against 320 ns with a CPU each). It changes nothing else.

`setAffinity` is best-effort, and on **Apple Silicon it does nothing at all** — silently. macOS has no
`pthread_setaffinity_np`, so qb calls `thread_policy_set(THREAD_AFFINITY_POLICY)` instead, a flavor
arm64 macOS does not implement: it answers `KERN_NOT_SUPPORTED` for every core (measured on an Apple M4
Pro, Darwin 25.6.0: `ret == 46`). qb takes that as success on purpose — failing would warn once
per core on every run — so no caller and no log learns the pin never happened. Even on Intel macOS the
affinity tag is a scheduler *hint* that groups threads onto a shared L2, not a pin to CPU N. Hard per-CPU
pinning is real only on Linux (`pthread_setaffinity_np`) and Windows/MSVC (`SetThreadAffinityMask`).
**Never assume a pin took effect: ask `qb::CPU::ThreadPinningSupported()`** (`qb/system/cpu.h`), the one
way to tell "pinned" from "silently not pinned". A refused pin never fails core init either way.

### Async I/O — standalone `qb-io`

```cpp
#include <qb/io/async.h>
qb::io::async::init();                       // per thread; self-initializing thread_local
qb::io::async::run();                         // blocks until break_parent() or nothing is left to wait for; resumes coroutines
qb::io::async::run_once();                    // one iteration; waits only when nothing is ready to run
qb::io::async::run_until(some_bool_ref);      // until flag flips
qb::io::async::break_parent();                // stop this thread's run() loop
```

### Delayed work & timeouts

```cpp
#include <qb/io/async.h>
using namespace qb;                           // brings chrono literals (5s, 100ms, ...)

// Run a lambda on the current loop after a delay (chrono/qb::duration only):
qb::io::async::callback([] { /* captures NOTHING from an actor */ }, 100ms);
// delay <= 0 (or the no-duration overload) executes the lambda inline, NOT next iteration.

// NEVER capture `this` in the TIMED overload from an actor. The Timeout is owned by the event
// loop, not by the actor, so it fires after ~Actor(); and `if (is_alive())` inside it does NOT
// help -- is_alive() is a member read, so the guard IS the use-after-free. AddressSanitizer
// reports it as heap-use-after-free. From an actor, wait like this instead:
spawn([d = 100ms](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
    co_await ctx.sleep(d);                    // cancelled when the actor is killed
    ctx.template push<TickEvent>();           // work happens in on(TickEvent&), on a LIVE actor
});
// The one-argument overload is different and safe to capture `this` in: it runs INLINE, so the
// actor cannot have gone away between the call and the body.

// Three distinct primitives — pick by intent:
//   callback(fn, delay>0)  -> run after a REAL timed delay (timeout / deadline).
//   defer(fn)              -> run at the TAIL of the current loop turn (next tick, no delay,
//                             no timer). THE way to continue after the current handler unwinds,
//                             e.g. a handler that must destroy/replace the object it runs on.
//                             A deferred fn that itself runs the loop (run_sync, run_until)
//                             lets the OTHER deferred callbacks run inside that loop (3.4).
//   callback(fn) / fn()    -> run INLINE, right now (callback(fn) is NOT deferred).
// An actor's deferred closure must own its captures; defer does not extend actor lifetime.
// Never capture `this` and then call is_alive() from the deferred closure.

// Inactivity timeout (CRTP): implement on(event::timer&), call updateTimeout() on activity.
class Session : public qb::io::async::with_timeout<Session> {
    void on(qb::io::async::event::timer const &) { /* idle expired */ }
};
```

### A call that blocks — `offload` (3.3)

A coroutine suspends only at `co_await`. A call that BLOCKS — a cold file read, `getaddrinfo`, a KDF
sized for a login endpoint, the compression of megabytes — holds the loop thread, and under `qb-core`
every actor of the core with it. Run it on the offload pool instead; the coroutine resumes on its own
loop, which keeps turning meanwhile. _(offload.h:24-40, :313)_

```cpp
#include <qb/io/async.h>
// standalone qb-io (or a spawn_detached body): a pool thread runs the call, this loop turns on
auto n = co_await qb::io::async::offload([](std::vector<char> b) { return b.size(); }, std::move(bytes));
// inside an actor's spawn() / context(): the actor-scoped form -- a kill ends the WAIT at once
auto h = co_await ctx.offload([](std::uint64_t x) { return x * 6364136223846793005ULL; }, std::uint64_t{42});
```

- **Values in, values out.** `fn` and `args` are decayed and COPIED at the call (like `std::thread`),
  invoked on a pool thread and destroyed there; the result is a value — a reference result does not
  compile — handed back by `co_await`, which also rethrows what the call threw. _(offload.h:202-213)_
- **The callable runs on ANOTHER thread.** No `this`, no actor, no qb-io object, no coroutine, nothing
  the loop owns — and `listener::current` inside it is the POOL thread's. Capture values only.
- **A running call is never interrupted.** A frame destroyed while its call runs (a `when_any` loser, a
  cancelled scope, a killed actor's `ctx.offload`) is not resumed: the result is destroyed on the loop and
  counted in `offload_stats::discarded`. A bare `offload` inside an actor is NOT woken by a kill — it
  waits on, as a bare `sleep` does — so inside an actor write `ctx.offload`. _(Actor.h:2476-2479)_
- The pool is process-wide and starts with the first `offload` (no thread before it), two threads unless
  `qb::io::async::set_offload_threads(n)` ran first (`false` once started);
  `qb::io::async::current_offload_stats()` reads `threads` / `submitted` / `completed` / `discarded` /
  `queued` without starting it. _(offload.h:107-130)_ A loop with an offload in flight counts as busy
  (`has_work()`): a `VirtualCore` parks INSIDE it and the pool's `ev_async` send ends the park.
  _(offload.h:49-59)_
- **A connect by name resolves ON the loop, then tries every address (3.3).** `tcp::connect(uri, ...)` and
  its coroutine form run `getaddrinfo` before the first `connect` syscall, then try the addresses in order,
  each within its share of the deadline (`tcp::connect_attempt_budget`); a TLS failure on an address that
  answered is final. For a name whose lookup may be slow, resolve on the pool and connect over the list —
  `host` is the name TLS presents and verifies. _(tcp/connector.h:163-202, :1486; tcp/socket.cpp:115-134)_
- **`qb::io::uri` retains scheme case, but default ports do not depend on it.** `hTtP://host/`
  and `HtTpS://host/` resolve to 80 and 443 when no port is written; a written port wins, and an
  unregistered scheme has no implicit port (`u_port() == 0`). A `uri` may have static storage: the table
  of default ports is a constant. _(uri.cpp:878-896; uri.cpp:1296-1300; uri.h:599-609)_
- **An empty URI query is still present.** `has_query()` reports the delimiter: `/p?` is true and `/p` false even though `encoded_queries()` is empty in both. Presence survives copy/move and is independent of edits to `queries()`; assigning new text recomputes it. _(uri.h:632-634; uri.cpp:1241-1249; uri.cpp:1309-1320)_

```cpp
auto eps = co_await qb::io::async::offload([](std::string h) {
    std::vector<qb::io::endpoint> out;
    qb::io::socket::resolve_v4(out, h.c_str(), 443); // getaddrinfo, on a pool thread
    return out;
}, std::string{"api.example.com"});
auto s = co_await qb::io::async::tcp::connect<qb::io::transport::stcp>(std::move(eps), "api.example.com",
                                                                       std::chrono::seconds{5});
```

- **`co_await` what the factory returns; an awaiter is never copied (3.3).** The connect awaiters
  (`tcp::connect`, `connect_with_socket`, `starttls_connect`), `select`'s and `when_all` / `when_any`'s are
  neither copyable nor movable: each destructor deactivates, or reclaims through, a state a copy shared, so the
  copy destroyed first left the live awaiter never resuming (Huly QB-302). Await the prvalue, or name it once
  (`auto op = tcp::connect(u); co_await op;`). _(tcp/connector.h:1369; combinators.h:196; channel.h:1881)_
- **A pending TLS handshake is watched in ONE direction (3.3).** As before, the connector steps the socket type it is
  given through that type's `handshake_status()` and arms what its `handshake_wants_write()` reports -- write when OpenSSL's output did not fit, read otherwise;
  a hand-driven handshake does the same, never both: a connected socket is always writable, so a write watch
  on a handshake that waits to read spins a level-triggered loop until the peer answers (Huly QB-301).
  _(ssl/socket.h:828; tcp/connector.h:535)_
- **A TLS read that must write first, a TLS write that waits for the peer: the io objects wait for what OpenSSL waits
  for (3.4, Huly QB-1270).** A handshake met mid-connection -- a renegotiation (a TLS 1.2 client answering its
  server's HelloRequest, a server answering a client's ClientHello its context allows), a client certificate asked for
  after a TLS 1.3 handshake, a server's own flight, which its first reads drive -- makes `SSL_read()` write and
  `SSL_write()` wait for the peer's next message. `ssl::socket::read()` then answers -1 with a would-block and
  `read_wants_write()` true when the socket refused that write (an `ENOBUFS` it met included: the session goes on
  where OpenSSL keeps it); `write()` answers 0 and `write_wants_read()` true when OpenSSL waits for the peer; a
  handshake step that meets such an error (a server's flight, a ClientHello) is kept too -- `handshake_status()` 0,
  `handshake_wants_write()` true; a blocking `connect()` still fails on it. `io<>`, `input<>`, `output<>` and the
  sessions watch writability ALONE for that read -- readability beside it, with input queued behind the peer's message,
  woke the loop on every pass -- and readability alone for that write, the read pass writing again. A handshake under
  way after the first (`rehandshaking()`: `SSL_in_init()` once connected) is driven by `io<>`'s read and output waits
  for its end (not during a `close_after_deliver()` drain, its read pass off, nor on `output<>`: their write still
  drives it): OpenSSL takes the peer's application data then from `SSL_read()` alone, and a write made during a
  renegotiation whose server sent data behind its HelloRequest ended the connection; a renegotiation OpenSSL deferred
  behind a record it held for a full socket is started by a read `io<>` makes once that record has left (through 3.3
  it never started: the loop waited for readability). An empty arm made before or during the wait
  (`ready_to_write()`, `publish()` with no operand) still earns its `eos`; the read's writability earns none. An
  `io<>`, `input<>` or `output<>` started on qb's TLS socket before the first handshake is over drives it to its end with nothing
  published, on an accepted socket or on one `n_connect()` opened (`read_wants_write()` says whose step is first). A read
  dispatched for input the session held (QB-86's read cap) waits the same way, nothing is fed after a read that must
  write first, and `start()` / `ready_to_read()` keep writability alone during the wait (`io<>`'s `ready_to_read()`
  while its protocol is in place). A hand-driven socket does the same. Through 3.3 a read that had to write waited for
  readability: the peer, waiting for that message, sent nothing more and the connection stalled until a timeout (an
  `ENOBUFS` there ended it); a write waiting for the peer kept writability watched and the loop dispatched it on every
  pass. A TLS 1.3 KeyUpdate the peer requests is answered by the next `write()`, never by a read.
  _(ssl/socket.h:847-866, :869-880, :882-896; ssl/socket.cpp:1482-1547, :1568-1627, :958-988, :1323-1332; io.h:6943-6944, :5064-5072, :5339-5364, :5775-5776, :7055-7060, :5137-5143, :5590-5591, :5617-5623)_

### What a parked coroutine waits on — `dump()` (3.3)

A coroutine that never resumes says nothing by itself. `CoroutineScheduler::dump()` lists the coroutines
parked on THIS thread — the roots it owns, by the name given at spawn, and, with suspension tracking on,
what each one waits on, for how long, and the coroutine it awaits — longest waits first. _(scheduler.h:1030)_

```cpp
// on the thread that runs the coroutines (a VirtualCore thread: inside a handler, onInit, a coroutine)
auto &sched = qb::io::async::listener::current.coro_scheduler();
sched.set_suspension_tracking(true);                           // per thread; off by default
spawn("fetch-price", [](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> { /* ... */ });
sched.dump(std::cerr); // "fetch-price" 0x… task 2.1 s -> 0x… ask 2.1 s
```

- **Off costs one branch.** Every awaiter of qb and of the modules records in `await_suspend` — first, or, a
  task's and a generator's, last, just before the transfer: while no thread tracks, names or not, it is one load of
  a process-wide count and one branch — no thread-local access, no clock, nothing in the frame. On, a suspension
  records its kind and the CPU counter. _(scheduler.h:1016)_
- **A name is given at spawn** — `spawn("name", fn)`, `spawn_detached("name", fn)`, the scheduler's
  `spawn(name, task)` — and lives as long as the frame; an unnamed spawn stores nothing. While a named coroutine
  lives, every frame destruction on its thread pays one name lookup and on another thread one thread-local read;
  suspensions pay nothing for names. _(Actor.h:1561, scheduler.h:994)_
- **An awaitable of your own labels itself**: `qb::io::async::track_suspension(h, "my queue")` first in its
  `await_suspend`. One that does not leaves the coroutine with the record of its PREVIOUS wait, ageing.
  `scripts/check-awaiter-tracking.py` holds every awaiter of qb and of the modules to it. _(tracking.h:209)_
- **An `await_suspend` that can throw returns `bool`, never `void`** (`return true;` = stays suspended): MSVC,
  optimising, unwinds a coroutine wrongly for an exception that leaves the `void` form, and destroys objects never
  constructed. A class deriving from `awaiter_base` keeps its `void` override and adds beside it
  `template <typename Promise> bool await_suspend(std::coroutine_handle<Promise> h)`, which calls it and returns `true`.
  `scripts/check-awaiter-return.py` holds qb, the modules and the examples to it. _(awaiter.h:162)_
- **A closure that keeps a copy of what a reference names says so: `[name = name]`, never `[name]`** (`std::string const
  &name`, `T &&name`, `auto &&name`). MSVC takes the copy a bare name makes for one that cannot throw, and a
  `std::bad_alloc` there ends the program; and the member is `const` for a reference to a const, so that moving the
  closure copies it. A value, a pointer and `[&name]` are not concerned. `scripts/check-reference-capture.py` holds qb,
  the modules and the examples to it.
- **An awaitable whose destructor undoes something is not copyable**: one that registers a queue node, a parked
  handle, an `on_cancel` id or a timer for its coroutine, and undoes it in its destructor, deletes its copy, move and
  both assignments -- as `channel<T>::send_awaiter` does -- or a copy destroyed first undoes it for the live one (a wait
  that never resumes, a grant returned twice). `co_await` what the factory returns, or name it once and `co_await` the
  name. `scripts/check-awaiter-copy.py` holds every awaiter of qb and of the modules to it. _(channel.h:332)_
- A `parked_coroutine` gives `frame`, `name`, `kind` (`"sleep"`, `"io"`, `"ask"`, `"mutex"`, `"task"`, … —
  `"watcher"` for a coroutine parked on a loop watcher with no record), `age`, `waits_on` (the awaited
  coroutine, for `"task"` and `"generator next"`) and `root`. Call `dump()` on the scheduler's thread; it allocates. _(scheduler.h:579)_

### Network actors via `qb::io::use<>`

Inherit a CRTP helper to get a transport, in/out buffers, and protocol wiring. Declare
`using Protocol = ...;` and implement `on(Protocol::message&&)` plus I/O events
(`on(event::disconnected&&)`, etc. — never `on(event::X&)`, see the handler rule below). Verified helper shapes (`_Derived` is your type):

- TCP: `qb::io::use<T>::tcp::client<Server=void>`, `::tcp::server<Session>`, `::tcp::acceptor`,
  `::tcp::io_handler<Session>`.
- TCP+TLS: `qb::io::use<T>::tcp::ssl::{client,server,acceptor,io_handler}` (needs `QB_HAS_SSL`; the TLS headers
  `#error` without it, so guard their include the same way -- 3.3, Huly QB-1015).
- UDP: `qb::io::use<T>::udp::server`, `::udp::client` (datagram-oriented, no per-peer session demux). A datagram
  carries whole frames: what the protocol leaves of one is reported as `event::pending_read`, then dropped (since 3.3).
  Nothing the protocol keeps of one frames the next, at the end of a read or after a `start()`, and one the framer
  refuses -- `not_ok()` in `getMessageSize()`, a size past `max_message_size()` or past what is buffered -- is dropped
  and counted in `dropped_reads()`, the protocol usable again; so is one the protocol frames and cannot decode, when
  its `onMessage()` calls `this->refuse_message()`, as `json` and `json_packed` do (Huly QB-1423). `not_ok()` in
  `onMessage()` or in a handler, or `disconnect()`, ends the object (since 3.4, Huly QB-1381).
  What concerns ONE datagram never ends the object: a datagram a read cannot keep whole (past 65527 octets, or past the
  room under the read cap), a send ONE destination refuses (on Linux an AF_UNIX one that shut its receiving side,
  named, other than the peer: `EPIPE`), an answer to an AF_UNIX peer that does not read (its queue
  full: dropped at that refusal -- a burst past the queue to a peer that has not read loses the rest, the peer a
  Linux socket is connected to and its own buffer full waited for, the kept datagram tried again at a bounded rate,
  50 ms at most between two tries --, never retried for ever ahead of every other answer; what is queued for an
  AF_UNIX destination outside a read is written at the loop's next iteration), the report of
  an earlier send (a Windows ICMP report, a connected POSIX socket's), a sender whose address no endpoint holds -- that
  datagram is dropped and counted (`dropped_reads()` / `dropped_writes()`), and the object reads and sends on (since
  3.4, Huly QB-1284). A late report that answers a SEND on a connected POSIX socket is counted and costs that send
  nothing: the datagram is sent once more in the same call. On macOS a datagram longer than the socket's send buffer
  (9216 octets by default over IP, 2048 over AF_UNIX) is taken by `publish()` and dropped at its send, counted:
  `transport().set_buffer_size(n)` raises that bound. What the socket refuses for good ends it: its own shutdown for sending (`EPIPE`, `WSAESHUTDOWN`)
  -- but on Linux for a datagram an AF_UNIX socket NAMES to another destination, dropped, so an unconnected one shut
  for sending drops what it names for ever --, a peer it is connected to that shut its receiving side (Linux `EPIPE`,
  macOS `EINVAL`) or exited (Linux: `ECONNREFUSED` at its next send to that peer, named or not, whatever the peer --
  a datagram named to the peer it was adopted connected to goes unnamed, through the association; the socket is
  closed then, as at every end a socket error makes, whoever ended the object; macOS `ECONNRESET`). A datagram an async object SENDS is what ONE publish expression appends -- `*this << a << b <<
  end;`, `publish(a, b) << c;`, or one builder held by name, `auto &&d = publish(); d << a; d << b;`, during its scope
  while nothing else touches the object's datagram (another expression or builder, `publish_to()`, another destination
  or a `write()` seals it there, what it took before staying queued, complete; a raw `out()` append goes into it) --:
  two statements are two datagrams, whatever the loop does between them, and batching several messages into one
  datagram is one expression or one named builder. `publish` unqualified is the async base's in `udp::server` and
  `udp::client`; in a class of your own over an async base and `transport::udp` -- both declare the name: it is
  ambiguous there -- write `using qb::io::async::io<Mine>::publish;` (or `output<Mine>`), or publish with `*this <<
  a`. The transport's is spelled `qb::io::transport::udp::publish(data, size)` -- from `qb::`: the name before a `::`
  is looked up among namespaces and types alone, and `transport::udp` names the transport only where `qb::io` is in
  scope (inside it, or behind `using namespace qb::io;`) --; `publish(<pointer to char>, <integer>)` is refused at
  compile time, never taken for two
  operands -- write `publish() << text << number` --, where the integer is no character type nor `bool`: a text and a
  character, or a flag (`publish("PONG", Protocol::end)`, `publish(name.c_str(), '\n')`, `publish("on=", true)`), are
  two operands, as on a stream object (`signed char` / `unsigned char`, the `int8_t` / `uint8_t` lengths, are
  integers). A publish expression
  must not contain a `co_await`, nor an operand
  that runs the loop (a nested `run()`, qbm-redis's `Redis::await()`): its datagram may be split where the loop ran --
  the head leaves alone --, and a coroutine frame destroyed at that suspension ends it as a normal one, the head
  leaving, unless another exception unwinds then, which cuts it (the object must outlive the frame); a build without
  NDEBUG asserts the rule at each operand and at a normal end (keyed on the loop's passes: an aid, no guarantee -- under
  a `VirtualCore` the same misuse may stop one run and pass another). Await into a local first, `auto v = co_await
  f(); *this << a << v;` -- and on an object that reads save the source first: every read that delivers makes its
  sender the destination, `auto to = getSource(); auto v = co_await f(); setDestination(to); *this << a << v;` -- `to`
  a copy (never `const auto &to`: the object's own source, which every read rewrites), and the object's destination
  from then on, until its next read that delivers; where the destination must stay what it is, `publish_to(to, data,
  size); ready_to_write();`. It leaves whole or not at all: an operand past `MaxDatagramSize` or the
  write-buffer cap, or one that throws -- or anything that unwinds the expression -- cuts that datagram alone, the
  operands after a refusal or a throw in it refused; the datagrams before it leave (the cap also ends the object,
  `buffer_overflow`, whichever operand met it); the loop is asked for what an expression took and is still queued,
  never for a datagram it cut nor for an empty queue (no `eos` for them) nor of an object that is ending.
  A RAW `out()` build the transport refuses leaves its mark in the queue -- `pendingWrite()` counts it, the next
  `write()` retires it, counts it (`dropped_writes()`) and answers `ErrDatagramDropped`, nothing of it is sent --, so
  `t.out() << m; while (t.pendingWrite()) t.write();` on the bare transport loses the refused message alone.
  `publish_to()`, the transport's `publish(data, size)` and a raw `out()` build ask nothing of an async object's loop:
  what a HANDLER queues through them leaves with the write half of its dispatch -- every datagram, 64 a pass at most,
  what is left written before the object reads again, and the whole queue when the handler ended its object
  (`disconnect()`, `stop()`: no budget, up to the write-buffer cap and the socket's refusal; an object DESTROYED with
  datagrams queued has sent its last pass alone, 64 at most, 3.3.0 one). A `write()` of the application's own that
  takes nothing ends the pass and never suspends the reads. Outside the dispatch of a message `ready_to_write()`
  after them sends what they queued (a STREAM object's raw
  `out()` build is the same: its handler's dispatch writes it, and watches writability for what the socket did not
  take; anywhere else, `ready_to_write()`). `operator<<` and `publish()`
  of a datagram object
  return that datagram as it is built, no longer the object: `auto &&r` and `auto r` hold it by name as `publish()`
  returns it, `const auto &r` too (no `<<`, its end delayed to that scope's end), past a second `<<` as
  well; `auto &r` does not compile (write `auto &&r`). An operand is taken by the datagram's own `<<` and
  written by the transport's pipe: a `pipe<char>` goes in at any position. An application's free `operator<<` TEMPLATE
  for its type (`template <class S> S &operator<<(S &, T const &)`, found by ADL) serves a datagram object again: a
  const operand after the first of a chain -- 3.3.0's octets, in the expression's one datagram --, an operand of
  `publish()` and one chained to what `publish()` returned are given the DATAGRAM being
  built for their stream, and what the operator writes there, one chain or several statements, goes into that one
  datagram (the builder's own `<<` is a member of a base of it: the application's template is the better match for it,
  as it is for the object). A const operand that comes FIRST on the object, `*this << x`, is given the object, as in
  3.3.0: written `return s << a << b;` its chain is one datagram, as it was (what the chain returns converts to the
  object), and written as statements it publishes one datagram a statement. A NON-const operand or an rvalue for a
  template that takes `T const &` is not portable: first on the object, clang, clang-cl and MSVC refuse it as
  ambiguous and g++ takes it with a warning; to `publish()`, clang refuses it and g++ takes it. Pass it const,
  or give T a `qb::allocator::pipe<char>::put<T>` specialization (qb's own hook, `qb::json`'s: every position, every
  compiler), or format it first. That put
  appends to the pipe it is given and must not TOUCH the object it is put into -- no publish to it, no raw `out()`
  append, no `publish_to()`, no other destination, no `write()`, no read, no `close()`: the datagram's record is
  half-written while a put runs (a build without NDEBUG asserts it where the touch is made; in a release build the
  misuse is undefined behaviour). An operand's EVALUATION may: it runs before the append. A
  derived class's `operator<<` that forwards to the base's publishes a datagram an operand. Through the raw transport
  (`out() << x`) a datagram is what is appended between two seals -- a write, a read that delivers, another
  destination, a `publish_to()` that queues, `close()` --, and on an async object the next publish expression, its end
  and its `start()` seal a raw build too; the expression that finds a raw build OPEN asks the loop to write it, and
  one sealed by anything else waits for the next write pass -- `ready_to_write()`, outside a message's dispatch (since
  3.4).
- QUIC/HTTP3: `qb::io::use<T>::quic::{client,server,io_handler}` (needs `QB_HAS_QUIC`).
- A server-associated TCP session's `ip()` returns an owned `std::string` from its socket's lazy peer-IP cache. Failed/non-IP lookups are not cached; socket moves transfer the cache, while close, raw release and low-level connection attempts invalidate it. After a raw-handle/static-helper peer mutation, call `transport().invalidate_peer_ip()`. Custom transports without a compatible `peer_ip()` retain their endpoint fallback. _(src/qb/io/async/tcp/client.h:239-253; src/qb/io/system/sys__socket.h:1316-1327)_
- QUIC `smoothed_rtt(connection_id)` is an optional per-peer duration, not the server's aggregate statistic. `set_accepting_connections(false)` asks a live listener to refuse new handshakes while known CIDs continue; check its boolean result. `peer_endpoint(connection_id)` (since 3.4) tells the peer's address, the last one it has proven: key a per-client limit on it, never on what a request says. Custom backends inherit `nullopt` / `false` defaults, so callers must choose an explicit fallback rather than assume these capabilities exist. Neither endpoint call creates a missing backend. _(src/qb/io/quic/backend.h:109-113; src/qb/io/async/quic/endpoint.h:1845-1853; src/qb/io/quic.cpp:1106-1127,3697-3705)_
- QUIC `extend_stream_credit` updates the backend immediately. The endpoint flushes it synchronously outside event dispatch and batches it until the current handlers unwind inside dispatch; direct native callers explicitly drain packets after granting credit. _(src/qb/io/async/quic/endpoint.h:2075-2112; src/qb/io/quic.cpp:879-912)_
- Native QUIC `wants_write()` exposes the due writer attempt; readiness can produce an empty packet vector. Queued data the transport refused -- stream or connection credit, congestion window, pacing -- does not make an attempt due: a read, a credit grant or the SDK timer does, so an endpoint never keeps EV_WRITE armed on refused data. _(src/qb/io/quic.cpp:609-616)_
- A stream ngtcp2 refuses for lack of its OWN credit is parked (`park_credit_blocked_stream`) until the peer's MAX_STREAM_DATA reaches `extend_max_stream_data_cb`; the writer goes on with the next stream, the DATAGRAMs and the control frames. With the connection's credit spent (`conn_get_max_data_left`), DATAGRAMs (never flow controlled) and control frames still go out. _(src/qb/io/quic.cpp:1978-1986,1996-2002,2448-2453)_
- QUIC `max_streams_bidi` / `max_streams_uni` are concurrent peer-stream quotas. For a peer-initiated bidi or uni stream that reached `stream_open_cb`, the native backend returns one same-direction slot on close; ngtcp2 renews implicitly opened streams itself. _(src/qb/io/quic.cpp:1725-1726,2455-2508)_
- QUIC's limit on the streams THIS side opens is cumulative and raised by MAX_STREAMS as streams end: before an open that may go past it, read `bidirectional_streams_left()` / `unidirectional_streams_left()` (since 3.4) -- a `std::optional`: 0 when the credit is spent AND when the connection is not up, one value for both; no value when the backend does not tell its credit (no raise will come) -- and at 0 wait for `event::stream_limit_raised`, told for the initial limit after `connected`, then per raising MAX_STREAMS. An `open_bidirectional_stream()` past the limit throws `std::runtime_error` and opens nothing. _(src/qb/io/async/quic/endpoint.h:2722-2755; src/qb/io/async/quic/events.h:131-139)_
- The event loop's kill of a QUIC endpoint's watcher -- `fd_kill()`, for a socket the loop's backend cannot watch or finds closed -- fails the endpoint's transport (since 3.4, Huly QB-1284; 3.3.0 read the kill as readiness, and the watcher was not started again). The endpoint tests it first in its I/O handler (`killed_by_its_loop()`), then `fail_on_the_loops_kill()`: the close is told with `transport_error`, the `system` code space, the socket's error -- EBADF for a socket gone, else ENOMEM (WSAENOTSOCK, WSAENOBUFS on Windows) -- and the phrase "the QUIC endpoint's UDP socket was refused by its event loop". A client's transport fails as a failed read fails it; a server tells each connected peer's close in the order of their ids, then connection 0's, each once. The watcher is not started again there: a `listen()` or `connect()` starts the next transport. _(src/qb/io/async/quic/endpoint.h:2598-2600,3128-3153; src/qb/io/async/listener.h:2644-2655,2666-2669)_

### A client that keeps its connection — `<qb/io/reconnect.h>` (3.3)

`qb::io::connection_state`, `qb::io::down_reason`, `qb::io::gap_reason` / `qb::io::gap_info` and
`qb::io::reconnect_policy` are the shared vocabulary of the clients that keep a connection (the qbm-redis
client and consumers, the qbm-pgsql connection, the qbm-http clients); qb-io itself runs no such client.
What such a client promises: it walks `idle -> connecting -> handshaking -> ready`, and from `ready`
either `reconnecting` (a lost connection while a reconnection run is armed) or `down`, its only terminal
state; an explicit `disconnect()` is terminal whatever the policy, only a peer's loss starts a run.
Every connection, the first included, runs its handshake (the protocol's, the user's hook, the session
replay) before any user byte, and `is_connected()` means `ready`. A refused handshake is terminal
(`handshake_refused`); a transport failure during one is only one more attempt. In-flight work fails
once, with the reason of the loss; nothing waits for ever. A stream that survives a reconnection or an
overflow says so in band, with one gap marker. What becomes of work submitted outside `ready` is each
client's documented policy: qbm-redis HOLDS it until the client is ready, up to its command timeout;
qbm-pgsql REFUSES it.

The shared `reconnect_policy` grows its delay in integer milliseconds. Stop at the cap or at a
stationary value (zero, multiplier at most one, or truncation back to the same millisecond); the
attempt count must not make a stationary backoff more expensive. Apply jitter once after growth,
never to a zero delay, and cap the jittered result at the largest whole millisecond representable by
`qb::duration` before converting it back to nanoseconds.

### Coroutines inside an actor

**Use `spawn()`. It is the default and the safe one.** `spawn()` binds the coroutine to a per-actor
cancellation scope: when the actor is killed or destroyed the scope is cancelled, any coroutine parked
on a *cancellation-aware* await (`ctx.sleep`, `ctx.cancellation_point`, `ctx.until_cancelled`,
`ctx.cancellable`, and everything in the patterns library — `qb::ask` and friends) wakes on the next
loop iteration, throws `qb::io::async::cancelled_error`, and unwinds cleanly (destructors and `catch`
blocks run). A killed actor therefore cannot leave a coroutine parked on a long timeout or a dead
socket. `spawn()` hands the lambda a `qb::ScopedCoroContext`. _(Actor.h:1516-1551)_

```cpp
#include <qb/actor.h>
#include <qb/io/async.h>

class Fetcher : public qb::Actor {
public:
    qb::io::async::task<bool> onInit() override {
        registerEvent<FetchEvent>(*this);
        co_await context().sleep(1ms);        // cancel-on-kill, usable inside onInit()
        co_return true;
    }

    void on(const FetchEvent &e) {
        auto key       = e.key;               // copy by VALUE, BEFORE the first co_await
        auto requester = e.getSource();       // ditto - `e` is dead after the handler returns
        spawn([key, requester](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            co_await ctx.sleep(50ms);         // cancelled if the actor is killed meanwhile
            // `this` and every actor member are off-limits from here on.
            ctx.push_to<ResultEvent>(requester, key);   // talk back only through ctx
            co_return;
        });
    }
};
```

**The lifetime rule, precisely.** The cancellation scope bounds *how long the coroutine can stay
parked*; it does **not** make member access after a suspension legal. Between two `co_await`s the
actor can be destroyed, and the coroutine frame outlives it. So:

- **Capture everything by value before the first `co_await`** — never `this`, never a reference or
  pointer to an actor member, never a reference to the event (the event's storage is recycled as
  soon as the handler returns).
- **After any `co_await`, the only legal channel back is the context.** `ctx.push<E>()` /
  `ctx.push_to<E>(dest, …)` / `ctx.broadcast<E>()` / `ctx.id()` / `ctx.time()` are safe by
  construction — the context stores the `ActorId` by value, and events addressed to a dead actor are
  dropped, not delivered into freed memory. _(Actor.h:1727-1733)_
- **`spawn()` must be called from the actor's own VirtualCore thread** (i.e. from a handler,
  `onInit()`, or `on(qb::LoopEvent const&)`).
- **Pass the lambda WITHOUT a trailing `()`.** `spawn(f())` invokes the closure to get a `task`, the
  temporary closure dies at the end of the full expression, and the coroutine — whose
  `initial_suspend` is `suspend_always`, so it has not started yet — resumes on freed captures. That
  is ASan-invisible stack corruption. `qb/scripts/check-spawn-dangling-closure.py` lints for it.
- **A lazy coroutine that accepts `task<T>&&` can outlive its operand.** `with_deadline` takes
  ownership at the call, so a temporary operation remains alive when the returned wrapper is
  stored and awaited later. When writing another wrapper coroutine, take a task parameter by
  value or move it into an owning frame before returning. _(coroutine/cancellation.h:1393,1451-1452)_

`qb::ScopedCoroContext` is a superset of `qb::CoroContext`. On top of `push`/`push_to`/`broadcast`/
`id`/`time` it adds the cancellation-aware surface: `sleep(qb::duration)`, `cancellation_point()`,
`until_cancelled()`, `cancellable(task<T>&&)`, `offload(fn, args...)` (3.3: a blocking call on the
offload pool, whose wait a kill ends — see "A call that blocks"), `child_token()`, `token()`,
`cancelled()`. A `child_token()` can be cancelled independently and detaches from the parent on child cancellation or destruction; public cancel hooks run before descendant propagation. _(Actor.h:2369-2480; coroutine/cancellation.h:287-304,399-400,417-432)_

`Actor::context()` returns that same `ScopedCoroContext` **wherever you hold the actor** — most
importantly inside `onInit()`, which is itself a coroutine (`task<bool>`) and gets no `ctx`
parameter. It is also what you pass to the free functions of the patterns library:
`co_await qb::ask(context(), target, req, 500ms)`. _(Actor.h:1567-1583, :2488-2492)_

**When `spawn_detached()` is the right tool — and only then.** It is the low-level form: the lambda
receives a plain `qb::CoroContext` (no scope token), and killing the actor does **not** cancel the
coroutine. It can outlive the actor only while the **same VirtualCore stays running**: a detached
task does not keep that core alive, and its loop exits when its last actor dies. Keep another actor
on that core alive until the task reports completion (or complete the work before shutdown). It cannot be used
with `qb::ask` or any patterns-library helper, all of which require a `ScopedCoroContext`; passing a
`CoroContext` there is a compile error, not a runtime risk. _(Actor.h:1456-1514;
VirtualCore.h:1780-1791; coroutine-detached.cpp:878-938)_
The core loop breaks when `__reap__()` reports the last actor gone. _(VirtualCore.cpp:1167-1169)_

```cpp
void on(const AuditEvent &) {
    auto sink = _sink;                        // by value, before the first co_await
    spawn_detached([sink](qb::CoroContext ctx) -> qb::io::async::task<void> {
        co_await qb::io::async::sleep(10ms);  // NOT cancelled if the actor dies here
        ctx.push_to<ResultEvent>(sink, qb::string<64>{"flushed"});
        co_return;
    });
    kill();                                   // safe only if a same-core keeper remains alive
}
```

Here `_sink` is a keeper actor **on this core**. It registers `ResultEvent`, remains alive while
the task sleeps, and kills itself only in `on(const ResultEvent&)`. Without that completion handshake,
the last actor can die before the timer fires; engine cleanup does not drive the orphaned task.

Introspection: `has_active_coroutines()`, `active_coroutine_count()`, `has_coro_scope()` (true once
`spawn()` **or** `context()` has lazily allocated the scope — `spawn_detached()` never does).
`task<T>` is move-only.

## Key patterns

- **Send to self / schedule** — `push<TickEvent>(id())` now, or, after a delay,
  `spawn([d](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> { co_await ctx.sleep(d);
  ctx.template push<TickEvent>(); })`. Do **not** use `qb::io::async::callback([this]..., delay)`
  for this: that timer outlives the actor and an `is_alive()` re-check inside it is itself the
  use-after-free.
- **Service (core-local singleton)** — `class Cfg : public qb::ServiceActor<CfgTag> {...};` add via
  `addActor`; reach same-core via `getService<Cfg>()`, any core via `qb::Actor::getServiceId<CfgTag>(core)`.
  The tag registers at static initialisation; register an image that brings one before `Main::start`.
- **Referenced child (same core)** — `addRefActor<Child>(args...)` returns a phase-aware
  `qb::ActorHandle<T>` (alias `RefActorHandle<T>`); `get()` resolves the live actor on demand
  and yields `nullptr` while the child is Activating, after a failed init, or once it died — never a
  dangling pointer. `operator->` requires `ready()` and asserts in debug when unavailable
  (`Actor.h:2660-2665`). It retains the exact incarnation and never resolves a replacement within the run.
  `ready_async()` captures that ID at the call, even if the handle changes before awaiting its task.
  Check `handle.valid()` before sending to its id; gate direct calls on `handle.ready()`.
  `addRefHandle<Child>()` is `addRefActor` marked `[[nodiscard]]` — same handle type, not a stronger or
  separately liveness-checked one: spell it so when you keep the handle, `addRefActor` for a fire-and-forget
  child. `RefActorHandle<T>` is a `using` alias of `ActorHandle<T>` (not a distinct class), kept for source compatibility.
- **Request/response with timeout** — prefer the native `co_await qb::ask(ctx, target, req, timeout)`
  (`qb::AskEvent`/`qb::Request<Resp>`, responder `qb::answer`, asker `resolve_ask`) over hand-rolled
  pending-state. `qb::ask` is a **free function** and its first parameter is a `qb::ScopedCoroContext` —
  the `ctx` of a `spawn()` body, or `context()` anywhere else. A `CoroContext` from `spawn_detached`
  does not convert and will not compile. _(patterns/request.h:337)_ When the request is built from
  a handful of values, use the **emplace** form `co_await qb::ask<E>(ctx, target, timeout, args...)`
  (`E` explicit; `ask_by<E>(ctx, target, dl, args...)` likewise): it constructs the event in the
  pipe slot instead of copying a cache-line-aligned temporary three times. _(patterns/request.h:370,457)_
  The target may be the asker itself — a scatter over every core's registry includes its own: the actor's own
  handler answers the request (Huly QB-1100). Not from `onInit()`: a self-ask before `onInit()` completes throws
  `std::logic_error` at once, since the handlers run only afterwards.
  Manual fallback: store pending
  state keyed by request id. In a `spawn` coroutine, capture the id and delay by value and use
  `co_await ctx.sleep(d); ctx.template push<TimeoutEvent>(request_id);`. Clear the entry on reply or timeout.
  Ignore late events. The actor cancels the sleep on death. A timed `qb::io::async::callback` can outlive it.
- **Response consumption (QB-1104)** — `resolve_ask(e)` returns true for delivery to a live operation
  or for discarding an obsolete own response. Do not process such an event as another request.
  False means unrelated/unsolicited work; correlation id zero remains uncorrelated. The same rule
  applies to `resolve_require`. An entry belongs to its owner's actor slot for good and records the
  exact incarnation that last held it; it is reused only for that slot, and an exhausted generation
  retires it. The table retains each slot's high-water demand plus those exhausted entries. The 22-bit domain allows 4,194,304 retained entries per worker;
  the ask past them throws `std::bad_alloc` at its `co_await`, cumulative actor churn included (3.4).
- **`qb::ask` is an awaitable, not a coroutine (3.2)** — `co_await qb::ask(...)` costs no coroutine frame: the
  operation (`qb::ask_operation<E>`; `qb::ask_emplace_operation<E, Args...>` for the emplace form) is built in your
  frame, sends nothing until awaited, and converts to `task<E>` where a task is needed (`task<E> t = qb::ask(...)`,
  `emplace_back` into a `std::vector<task<E>>`; the variadic `when_all` / `when_any` / `race` and `coro_with_timeout`
  take it as is). Never constrain on the return type being exactly `task<E>`. _(request.h:111, :202; combinators.h:66)_
- **Patterns library** (`<qb/core/patterns.h>`, header-only over the kernel — narrative home
  `qb/readme/4_qb_core/patterns_library.md`; signatures in qb.llm.api.md "Patterns"; recipes in the
  cookbook) — request/response (`ask`, `answer`, `ask_by`/`deadline`), discovery (`ping`,
  `require<T>`), idempotency (`answer_idempotent`, `dedup_map`), aggregation (`batcher`), streaming
  (`ask_stream` + `StreamRequest`/`yield_answer`/`end_stream`; chunks via `resolve_ask`),
  scatter-gather (`ask_all` incl. bounded sliding-window, `ask_any`, `ask_quorum`), resilience
  (`ask_retry`+`retry_policy.jitter`, `ask_guarded`+`CircuitBreaker`, `rate_limiter`, `bulkhead`),
  saga (`run_saga`), routing (`WorkerPool`), pub/sub (`PubSub`), supervision (`Supervisor`), run-time
  creation on another core (`spawn_on<A>(ctx, core, timeout, args...)` + a `qb::Spawner` per target core;
  the caller registers `qb::SpawnRequest`; the answer is the Spawner's, the caller times nothing, 3.4). All
  core-local; coroutine-side helpers are cancel-on-kill. A `PubSub` subscriber that dies without `unsubscribe()`
  stays listed until the bus's next sweep, each publication meanwhile one `not_found` dead letter: unsubscribe
  before dying. A sweep keeps a subscriber still in its `onInit()` (3.4), and what is published to it waits up to
  the core's stash bound (`kActivationStashCap`), past which its activation fails: subscribe once the awaits are done.
- **Testing actor code (3.4)** — `#include <qb/testkit.h>`: `qb::test::TestKit kit; auto probe =
  kit.probe<Filled>(0); auto desk = kit.add<Desk>(0, probe); auto run = kit.run([desk, probe](qb::ScopedCoroContext ctx)
  -> qb::io::async::task<void> { ctx.push_to<Order>(desk, 7); auto f = co_await qb::test::expect<Filled>(ctx, probe, 1s);
  ... }); EXPECT_TRUE(run) << run.describe();`. The probe is the DESTINATION handed to the actors under test (an event
  sent to the driver is not recorded); `expect` yields `std::optional<E>`, `expect_none` a bool, both bounded by a
  deadline on the PROBE's clock, the only one: the asker times nothing, so a stalled host delays the probe's answer
  and never stands in for it; a probe that is gone -- killed, ended, or never one -- throws
  `qb::test::probe_gone_error`, never an answer. An actor of the test that expects itself derives from
  `qb::test::Asker` (the driver is one): `expect` from any other actor throws `std::logic_error`, and an `Asker`
  watches the probes it expects on, so no expectation of an active `Asker` outlives its probe (an `onInit()`'s
  ends with the probe's answer, the asker's kill or the activation deadline: its core holds the watch's answer). In the scenario use `EXPECT_*`, never `ASSERT_*` (it `return`s; a
  coroutine cannot). A scenario that `qb::ask`s another actor names the exchange: `kit.run<Quote>(...)`, else the
  reply is a dead letter and the ask times out. One run per kit; `Main::stop()` is process-wide, so one kit at a
  time (Huly QB-57).
- **Discovery** — `require<Target>()`; handle `qb::RequireEvent` and gate on `is<Target>(event)`.
  The default `on(qb::RequireEvent&)` already routes replies to a pending `co_await qb::ping`/
  `qb::require` through `resolve_require(e)`, so the coroutine form needs no boilerplate — but if
  you **override** that handler for the fire-and-forget form, call `resolve_require(e)` first or
  every coroutine discovery on that actor hangs until its timeout. (Exactly `resolve_ask`'s rule.)
  There is **no `status` field**: presence *is* the status — a dead actor never replies. Prefer
  `co_await qb::require<Target>(context(), timeout)`, which correlates the replies for you.
  _(Event.h:940-953)_
- **Death watch (3.3)** — `registerEvent<qb::DownEvent>(*this); watch(id);` from any actor, of an actor on any core: one
  `DownEvent{watched, reason}` per watch. Target-down answers follow the destructor; `unknown` and `core_stopped` need no target destructor. `unwatch(id)` is final (no answer after it, even one
  in flight). Instance generations distinguish replacements; logical service watch tickets distinguish
  repeated watches of the same address. `qb::Supervisor(...,
  qb::supervision::watch)` restarts children gone for any reason. Death watch says *gone*; `co_await qb::ping` says
  *responsive*. _(Actor.h:518-546; DeathWatch.h:41-102)_
- **reply vs forward** — both reuse the received event (require a non-const `on(Event&)` handler).
  `reply(e)` swaps dest↔source; `forward(dest, e)` keeps the original source. Neither works on
  broadcast events (dropped). After the call the event is consumed — do not touch it. Both are
  eager and unordered. Across cores they try the ring immediately and can overtake earlier
  pushes. If the ring is full, they join the pipe. `push_reply(e)` / `push_forward(dest, e)` are the same answers taking the pipe,
  FIFO with everything the actor pushed to that destination — use them when an answer must
  follow what you pushed.
- **Blocking work** — `callback(fn)` calls `fn` inline; `callback(fn, delay > 0)` runs it later on
  the **same** core. Neither makes a blocking call non-blocking. Prefer a non-blocking API or
  `co_await ctx.offload(fn, copied_values...)` inside an actor coroutine; a worker actor is another
  option only when placed on a different core and returning the result by event. _(io.h:1925-1961;
  Actor.h:2449-2479; offload.h:313)_

## Invariants & gotchas (cite-backed; violating these = UB, terminate, or miscompile)

- **Actors are constructed only on a VirtualCore worker thread.** Never `new MyActor` from `main()` or
  an arbitrary thread (asserts). Use `Main::core(i).addActor<T>(...)` / `addActor<T>(core, ...)` /
  `addRefActor<T>()`. _(Actor.cpp:668-673)_
- **The actor object itself comes from its core thread's arena, not from `malloc`.** `qb::Actor` declares
  class-level `operator new` / `operator delete` over `qb::allocator::thread_arena` -- 16-byte size classes
  up to 1 KiB, LIFO reuse per class, chunks from `slab_cache`, no lock and no thread-local init guard on the
  hot path -- so a spawn-and-die burst recycles its own blocks while they are still in cache. An actor type
  above 1 KiB or with `alignas` above 16 falls through to the global allocator; a derived class that declares
  its own `operator new` / `operator delete` hides the base's (the pool hook; `qb::allocate_actor<T>` is the
  construction hook). Never `delete` an actor and never free one on another thread: the `VirtualCore` that
  built it destroys it, on its own thread, in the reap phase. Under AddressSanitizer the arena poisons a
  block it holds, so a read through a dead actor's pointer (a `this` captured by a loop-owned callback, a
  handle read without its gate) is reported as `use-after-poison` -- the report `malloc` used to give and
  the arena had taken away. _(Actor.h:569-590, thread_arena.h:126-171)_
- **An engine's per-core buffers outlive it, mapped, for the next engine; `region_cache::trim()` gives them back.**
  What a core builds that grows with the engine -- the router's handler table of each event type, the actor
  registry, the kill queues, the callback list, the broadcast snapshots, the receive buffer -- and the mailbox
  blocks are `qb::allocator::region_cache` regions from 64 KiB, not `malloc` blocks. A buffer a container outgrows
  is unmapped at once, so a running engine holds no doubling ladder; the final buffers of an engine that stops
  stay mapped; the next engine's containers grow straight into them (the largest cached region each can use), so
  a restarted engine builds without page faults. A process that wants that memory back between engines calls
  `qb::allocator::region_cache::trim()`, with `slab_cache::trim()` for the pipes' and the arena's slabs; nothing
  calls them for you. qb never calls `mallopt`: glibc's trim and `mmap` thresholds are the program's, and since
  3.3 the engine's buffers no longer move them. The io loop's and the coroutines' per-thread storage still goes back to
  `malloc` when a core's thread exits (Huly QB-1012). _(`qb/system/allocator/region.h`)_
- **`onInit()` is an async coroutine (`qb::io::async::task<bool>`) that may `co_await`; register each
  non-default handled event with `registerEvent<T>(*this)`** (five defaults are registered by `Actor`, unless opted out).
  `co_return true` activates; `co_return false` or throwing fails init. A synchronous dynamic failure
  returns an invalid handle, but a suspended init may already have returned a valid id before later
  failure removes the actor; a pre-start id is only a reservation. Gate use on readiness, not id validity.
  No scheduler is bound for that first resume: a `sleep(0)` or an inline callback that queues during
  it binds the loop's own on a cold path, so it lands on the loop's ready drain.
  _(Actor.cpp:668-683; VirtualCore.cpp:775-787, :948-960, :1316-1338; coroutine/scheduler.h:1279-1283)_
- **An `offload` callable runs on a pool thread, not on the loop.** Capturing `this`, an actor member,
  a qb-io object or a reference into the loop's state is a data race with the loop that owns it; hand
  the call values and take its result back by `co_await`. A running call cannot be interrupted, and a
  bare `offload` in an actor's coroutine is not woken by the actor's kill: `ctx.offload` is.
  _(offload.h:24-40; Actor.h:2476-2479)_
- **`push`/`send`/`broadcast` and the messaging hot path are `noexcept`.** A throw across that boundary
  (e.g. OOM growing the pipe, or a throwing event constructor) calls `std::terminate()`. Keep events
  small and allocation-light. _(Actor.h:1134-1140; Pipe.h:148-163)_
- **`send<T>()` is unordered; `push<T>()` is ordered.** Trivial destructibility is a guideline on `send`
  and a `static_assert` only when `T` derives from `qb::EventQOS0` — the one kind the cross-core flush
  may DROP undisposed. A DELIVERED event is disposed exactly once whichever primitive queued it, so a
  plain `qb::Event` owning heap is legal on both. Use `push` unless you have a specific reason — and
  "faster" is not one: `send` hands the event to the peer's ring at once instead of the pass's batched
  flush, which wins for ONE event with nothing behind it to batch (a request the sender then idles
  for) and LOSES on sustained traffic (all-to-all, 120 actors: 26.1 ns per round trip against `push`'s
  24.9, measured in the qb-vs-others benchmark, TUNING guide §9.6). _(Actor.h:1087-1092, :1149-1153)_
- **An actor lives on the core where it was created, for life: qb has no migration and no
  work-stealing.** `addActor<T>(core, ...)` is a topology decision, and the cost it decides is the
  core crossing: a ring of actors spread `i % cores` crosses a core on EVERY hop (112 ns a hop on two
  cores against 39 on one — 3.2.0 measured at its release candidate on g++-14 / WSL2, 154 against 45 on MSVC;
  3.1.0 read 169 against 55), while a framework that runs the receiver on the sender's worker never
  pays it. Put the actors that talk to each other most on the
  SAME core; spread across cores by traffic partition, not by actor count. _(measured in the qb-vs-others
  benchmark, TUNING guide §9.4)_
- **The idle-spin floor (`setIdleSpin`, 50 µs) is a policy, not a mechanism.** A core that really
  SLEEPS pays what the OS charges to wake it — ~10.6 µs on Windows (tick-free), ~25 µs under WSL2's
  hypervisor, a few µs on native Linux — for qb as for every framework; the floor decides how long a
  core keeps polling before it takes that sleep, so that a gap shorter than the floor never pays the
  wake and a longer one pays it once. Raise it to trade idle CPU for wake latency, lower it to trade
  the other way; `setLatency(0)` never sleeps at all. _(Main.h:318-335; measured in the
  qb-vs-others benchmark, TUNING guide §8.2)_
- **A `setLatency` under a millisecond sleeps a millisecond and a half on Windows, and what it says
  on Linux.** Both parks — the condition variable of a core that owns no io watcher (MSVC's `wait_for`
  rounds to whole milliseconds) and the loop of a core that owns one (wepoll's `epoll_wait` takes
  whole milliseconds, and the kernel adds its coalescing on top) — wake an idle core every 1.4–1.5 ms
  at `setLatency(100us)`, 1.4–1.8 ms at `1ms`, 10.5 ms at `10ms` (measured: an idle core's wakes per
  second). `setLatency(1us)` and `setLatency(1ms)` sleep the same there; only `setLatency(0)` goes
  below. On Linux 5.11 or newer the same core wakes every 163 µs at `100us`, 1.07 ms at `1ms`,
  10.05 ms at `10ms` through either park — the kernel's 50 µs timer slack plus a pass (the loop park
  through `epoll_pwait2`; an older kernel keeps `epoll_wait`'s whole millisecond for that park, the
  condition variable stays fine). _(measured in the qb-vs-others benchmark, TUNING guide §19)_
- **Every event payload must be trivially *relocatable* — on `push` as much as on `send`.** The
  runtime moves events with raw `memcpy` and abandons the source without running a destructor there,
  so no member may point into its own storage. A by-value `std::string` is exactly that shape on
  libstdc++ (short-string buffer addressed by an internal pointer) and is therefore invalid in an
  event even for a same-core `push`; `qb::string<N>`, `std::vector` and smart pointers are fine.
  Every other standard container goes behind a smart pointer, and so does a `std::function`: a `std::deque` is tied to
  its address in Microsoft's library, in Release too (iterating it after the hop faults), a `std::list`, a `std::map` or
  an unordered container in libstdc++ and in libc++, a `std::function` that stores a small callable in libc++ and in
  Microsoft's.
  In a Debug build of Microsoft's library (`cl`, `clang-cl`) a `std::vector` is fine because qb turns its iterator
  checks off: `_ITERATOR_DEBUG_LEVEL=0`, received by every target that links qb through CMake. A C++ library of the
  program compiled at another level does not link (`LNK2038`), or, as a DLL, links and corrupts memory: compile it with
  `_ITERATOR_DEBUG_LEVEL=0`. qb's headers refuse a source at another level (`#error`).
  `QB_ENABLE_MSVC_ITERATOR_DEBUG=ON` keeps the checks;
  then no event may hold a container by value.
  _(VirtualCore.cpp `__flush_all__`; Event.h `detail::event_wire::copy`)_
- **An event is aligned to one `EventBucket` at most** (the cache line, 64 bytes by default, which every event
  inherits from `qb::Event`). Every queue it crosses -- pipe, mailbox ring, activation stash -- places it on a bucket
  boundary and nothing stronger, so an `alignas` past that, on the event or on a member it holds by value, is a
  compile error since 3.3: a `static_assert` on `qb::detail::event_fits_bucket_alignment<T>` in the funnel every
  enqueue sink reaches (Huly QB-269). Until then it compiled and was constructed misaligned. Keep over-aligned data
  behind a pointer member. _(Event.h `detail::event_fits_bucket_alignment`, `detail::routing_safe_type_id`)_
- **`reply`/`forward` consume the event and need a non-const `on(Event&)`;** broadcast events can't be
  replied/forwarded. _(Actor.cpp:860-877)_ They are `send`-family: unordered relative to the handler's
  pushes. `push_reply`/`push_forward` are the `push`-family twins (same reuse, same guard, FIFO with
  your pushes to that destination). _(VirtualCore.cpp `push_reply`, `push_forward`)_
  Raw `send(Event const&)` uses `_self_pipe` directly only when the destination's logical core
  equals the current core; cross-core fallback still selects the destination pipe and clears
  `alive` in the copied header. _(VirtualCore.cpp:1583-1598, :2474-2479)_
- **`addRefActor<T>()` returns a phase-aware `qb::ActorHandle<T>` (alias `RefActorHandle<T>`);**
  check `valid()` before sending, because terminal core teardown returns an empty handle without constructing
  a child. `get()` revalidates the ID without writing through a const handle and returns `nullptr` while Activating, after failed init or after death;
  `operator->` requires `ready()` and asserts in debug if unavailable. Send to a valid `handle.id()`;
  gate direct calls on `handle.ready()`. Cross-thread deref of a `RefActorHandle` is a logic error.
  _(Actor.h:1407-1412, :1434, :2606-2629, :2660-2666)_
- **`getService<T>()` is the ONE lookup that is not phase-gated: it hands back a service whose async
  `onInit()` is still in flight AND one that has been `kill()`ed but not yet reaped.** Deliberate — it
  is what lets a service look itself or a peer up from inside its own `onInit()`, and what keeps a
  service that kills itself from a handler reachable for the rest of that turn — but it means the
  pointer says nothing about phase: `push` it an event (the dispatch gate defers to an Activating
  target and drops to a dead one) rather than read its state, and re-check `is_active()` yourself
  before a direct call that must not land mid-init or post-kill. `findActor`, every `ActorHandle` accessor and `is_actor_alive`
  require `is_active()`. The registry check `is_actor_alive_or_activating` keeps an actor from its
  constructor on, unless it is killed or its activation failed. _(VirtualCore.h:1279-1301;
  the inventory table Actor.h:881-925)_
- **A service tag registers before the cores, or not while they live.** Its 16-bit tag is
  process-stable, while every actual service incarnation has a nonzero-generation ActorId.
  First registration while a core lives remains refused: `getServiceId<Tag>()` yields an invalid
  ID and its service is not constructed (CRIT, debug assert). Ordinary slots use a separate bank;
  registering a tag before startup cannot shift already reserved ordinary IDs. Source:
  `src/qb/core/VirtualCore.cpp` (`__register_service__`), `src/qb/core/ActorId.h` (`service_address`).
- **Coroutine after `co_await`: never read actor members** — capture by value before the first
  `co_await`, communicate back only through the context. Prefer **`spawn()`** (`ScopedCoroContext`,
  cancelled when the actor dies) over `spawn_detached()` (`CoroContext`, not cancelled by actor death;
  it can finish afterwards only while another actor keeps the same VirtualCore running);
  both must be called from the actor's own worker thread. An exception escaping either body (other than
  `cancelled_error`) is caught by the wrapper and REPORTED on `std::cerr`; it reaches no caller, so catch it in the
  body and answer through an event. _(`spawn_detached` Actor.h:1514 / VirtualCore.h:1726-1738; `spawn` Actor.h:1551 /
  VirtualCore.h:1750-1763)_ The core loop breaks when `__reap__()` reports no actors. _(VirtualCore.cpp:1167-1169)_
- **A by-value parameter that the coroutine never assigns to: `qb::io::async::pin_frame_copy(param)` first** — clang
  older than 22 on x86-64 Linux / Intel macOS folds the copy into the caller's `byval` slot and spills it into the frame
  at alignment 8 while reading it at 64 (LLVM issue 159571): a layout-dependent crash at `-O2`/`-O3` that `-O0` and the
  sanitizers never show. The call emits no instruction and is a no-op on GCC, MSVC and clang-cl; every `qb::ask*` pattern
  coroutine opens with it (`qb::ask` itself is an awaitable, not a coroutine). _(coroutine/utils.h:404; request.h:286, resilience.h:500)_
- **Handle memory refusal at creation and suspension.** A new system block for a task or async generator reserves
  room for its wake on every scheduler on that thread. A refused reserve throws `std::bad_alloc` from creation or
  from construction of a later scheduler. For a program's own promise, the first qb wait that can queue the frame
  reserves at suspension, and the awaiter takes a queued wake back if the frame is destroyed before it runs (3.4).
  Catch failures of that reservation or wait registration at `co_await`. A refused `spawn`
  leaves ownership with the caller; a callable is called in the call, so what it was refused reaches who spawns too, and
  nothing has started. A wait that starts in several steps (`when_any`, `select`) undoes them when one is refused, and
  can be awaited again; `recv_for()` and `send_for()` are tasks: call them again. A wake with a reserved place survives refused growth; the end of a coroutine
  asks for no memory. On 64-bit builds allow 32 bytes per reserved place per scheduler before rounding.
  The next reservation check frees a spare when the active buffer covers the bound.
- **An over-aligned object in a coroutine frame is at its alignment only if the frame's `operator new` returns blocks
  aligned for it** — C++20 does not align a frame: GCC, clang and clang-cl lay it out from what `operator new(size)`
  returns (16-aligned by default; MSVC realigns). `task<T>` and `async_generator<T>` take the cache-line-aligned blocks
  of `detail::CoroutineFrameAllocator` (`QB_CORO_PROMISE_POOLED_NEW_DELETE()`), `generator<T>` an `operator new` that
  realigns an ordinary block (since 3.4 for the generators), so a `qb::Event` in their promise or held across a
  suspension is aligned (`kAlign`); past it the promise still is (`allocate_realigned`, 3.4), a frame local aligned past both the cache line and its promise is not. A coroutine type of your own
  needs its own aligned `operator new`, and a declared default constructor: an aggregate promise is built from the
  coroutine's arguments on GCC, clang and clang-cl. _(coroutine/task.h:240, :249; generator.h:98, :348)_
- **`on(qb::LoopEvent const&)` (ICallback) runs every loop iteration and must be fast/non-blocking;** blocking it
  stalls the whole core and every actor on it. _(ICallback.h:16-19)_
- **Configure cores/actors before `start()`.** `Main::core()` throws once the engine is running. A core
  with 0 actors fails startup. _(Main.cpp:967-969, :707-709)_
- **`Actor::time()` is the VirtualCore's cached nanosecond timestamp,** constant within one handler /
  `on(qb::LoopEvent const&)` invocation, and sampled on demand — the first call in a pass reads the clock, every
  later one in that pass returns it, a pass nobody asks reads none — and a core with no registered callback skips the tick phase, so its `LoopEvent` does not ask either. Inside `onInit()` there is no pass yet (pass 0), so it is
  the instant the first actor on that core asked — a real epoch value, shared by every actor on that core. It was 0 there through
  3.0.0, which made `qb::deadline_in(context(), d)` inside `onInit()` land in 1970 and every `ask_by` on that chain
  fail `timeout_error` without sending. No delay of qb-core reads it (3.4, Huly QB-1199): an async `onInit()`'s activation
  deadline, a `Supervisor`'s restart window, a `qb::deadline` (`deadline_in`, `deadline_at`, `remaining`, `ask_by`) and the clock
  `ask_guarded` / `rate_limiter::acquire(ctx)` hand their breaker and limiter are on `qb::mono_now()`, like the request deadlines. For a
  continuously-updating value use `qb::wall_now()` /
  `qb::unix_nanos(qb::wall_now())`. _(Actor.h:811-828; VirtualCore.h:1090-1102; VirtualCore.cpp:1735-1742)_
- **`getCoreStats()` reads the CALLER's own core; a view across cores is asked for, never read.** It returns a copy of
  `qb::CoreStats` — cumulative counters the core's thread writes and never resets: passes, events received, events
  published into another core's mailbox, publishes that met a full mailbox, `EventQOS0` drops, io callbacks.
  Same-core traffic is received and never "sent", and a counter moves after the event it counts was handled. Nothing
  is shared or atomic: to see every core, ask one responder per core (`qb::ask_all`). _(Actor.h:788-808; CoreStats.h:52-90)_
- **Metrics are pulled at scrape time, never pushed (Huly QB-154).** `qb::metrics::snapshot` (`<qb/core/metrics.h>`,
  plain values, no actor) is what a source reports -- families of counters, gauges and histograms -- and
  `qb::metrics::write_text()` renders it in the Prometheus text format 0.0.4. `engine.addActor<qb::metrics::Registry>(core)`
  on every core a scrape asks (`<qb/core/metrics_registry.h>`); an actor adds its counters with
  `getService<qb::metrics::Registry>()->add_source(fn)` (keep the returned `source_handle`: destroying it removes the
  source); `co_await qb::metrics::scrape(*this, getCoreSet(), timeout)` from a coroutine of an actor whose own core has
  a registry gathers every core -- that registry asks the others and receives the answers, so the scraping actor
  registers nothing. A core that does not answer is `qb_scrape_core_up{core} 0`, never an exception; a throwing source
  is dropped and counted, unless it was refused memory: `collect()` then throws, and the registry a scrape asked does not
  answer -- never a part for the whole (3.4). Nothing runs and nothing is shared between two scrapes: the counters stay the core's own
  integers. Names: `qb_<layer>_<name>_<unit>[_total]`, base units; a family made on several cores carries `core` or is
  summed by the merge. _(metrics.h:208; metrics_registry.h:198, :222)_
- **Autonomous listener metrics are dispatch metrics, not whole-loop metrics.**
  `describe_dispatch(snapshot&, TimingStats const&, uint64_t last_run_events, label_set)` in
  `<qb/core/metrics.h>` consumes `listener.dispatch_timing()` and `listener.nb_invoked_event()`
  on that listener's thread. The last run count is a gauge, never `_total`; timing families
  are omitted until `count > 0`. It installs nothing and reads no clock. Link `qb::core` for
  the model even without actors. Give listeners distinct labels so last/max gauges are not summed.
  _(metrics.h:283)_
- **A blocking handler shows in the pass time -- on a core that times its passes.** `CoreInitializer::setPassTiming()`
  (off by default, decided at thread start) fills `CoreStats::pass_time`, a `qb::TimingStats` of the core's passes
  with the park excluded: `recent_max`, the longest pass of the last one to two seconds, is the stall gauge. It costs
  two monotonic clock reads a pass; an untimed core reads no extra clock. A bare listener times its watcher dispatch
  with `listener::set_dispatch_timing()` instead.
- **An event that reaches no actor is a DEAD LETTER, reported by the core that dropped it -- never to the sender.** A
  unicast to a dead or unknown id (`not_found`), to a live actor with no handler for the type
  (`unhandled`), the stash of a failed async `onInit()` (`stash_overflow`, `init_failed`), an oversize tail (`oversize`),
  what is queued for a stopped core once its mailbox is full (`peer_stopped`, by the flush since 3.4, Huly QB-1370; what that
  mailbox still had room for is destroyed with the engine, unreported): each is disposed, counted in `CoreStats::dead_letters`, logged (the first
  16 of a core, then at powers of two) and handed as metadata to the core's `DeadLetterHandler`
  (`CoreInitializer::setDeadLetterHandler`, before `start()`; it runs on the core's thread). A broadcast that skips a dead
  actor and a QoS-0 drop are not dead letters, and an event reaching an actor that handles its type but was killed earlier
  in the SAME pass is skipped unreported (once the actor is reaped, its id is `not_found`). Delivery proof still needs an ack and a timeout.
  An id on a core the engine does not run lands on the FIRST core (`CoreSet::resolve` aliases it to index 0): a unicast is
  `not_found` there, and since 3.3 so is a `BroadcastId(c)` of such a core, which reaches no actor -- it used to be fanned
  out to every actor of the first core, a `KillEvent` so addressed killing them all (Huly QB-268).
  _(DeadLetter.h:42-63)_
- **A watch is answered exactly once; target-down answers follow that actor's destructor** — `killed` /
  `init_failed` / `init_threw` from its core. `unknown` for an id nobody holds and `core_stopped` for a stopped
  core require no target destructor. A watch takes effect when it reaches the target's core: one still on its way
  when that core stops is answered `core_stopped`, whatever ended the target meanwhile -- a test that expects the
  target's own reason must hold the target until the watch is registered (Huly QB-1072). Nothing follows `unwatch()`.
  A `DownEvent` whose type the watcher did not register is an `unhandled` dead letter; internal watch events never are.
  _(VirtualCore.cpp:1483-1511, :1936-1951, :2098-2142, :2177-2193)_
- **One listener per thread; never share I/O objects across threads.** Construct and destroy an async
  object on the same thread whose `listener::current` it bound to. _(async/listener.h:237-249; async/io.h:448-453, :468-469, :477-481)_
- **Don't call `async::run`/`run_once`/`run_until`/`run_sync`/`run_for` from inside a coroutine or actor
  handler** already under the scheduler — throws `std::logic_error` (asserts in debug). Inside an actor,
  drive coroutines via `spawn()` (or `spawn_detached()`), never `run_sync`. _(listener.h:2489-2503; mixin.h:63-71)_
- **The standalone drivers park, they do not sleep.** `run_until`, `run_sync` and `run_for` park a pass that
  did nothing in the loop's own backend: io readiness or a timer ends the park at poll latency, and the 1 ms
  cap only bounds a wait nothing ends (they used to sleep blind — 50 µs, 1 ms, 1 ms — and a sub-millisecond
  sleep is served at the millisecond on Windows, so a reply sat unread for 1–2.5 ms). The `status` of
  `run_until` is read unsynchronised: flip it on the loop thread, from a handler, a callback or a coroutine
  the loop runs — never from another thread. _(listener.h:2582; coroutine/utils.h:233, :307)_
- **`async::init()` is a no-op** (the listener is a self-initializing `thread_local`). Do **not**
  `listener::current.clear()` to "re-init" — it destroys live objects' kernel watchers and dangles
  them. _(listener.h:2469-2481)_
- **`callback(fn)` and `callback(fn, delay<=0)` run `fn` inline immediately,** not next iteration — despite the name they do NOT defer. To break re-entrancy (run after the current handler unwinds) use **`qb::io::async::defer(fn)`**, never a bare `callback` or a magic tiny-delay timer. _(io.h:1930-1970)_ _(listener.h:2547)_
- **Coroutine lambdas with reference/loop-variable captures dangle after the first suspension.** Store
  the lambda in a variable, pass loop vars by value, and pass `spawn_detached`/`spawn` the callable
  without trailing `()` so its closure is moved into an owning frame. _(scheduler.h:951-987)_
- **A coroutine scheduler destroys the coroutines it owns when it is destroyed** (sixteen passes at most), and
  abandons them -- destroying nothing, one WARNING line that names the order, the count in
  `abandoned_coroutine_frames_total()` -- only after its thread's `listener::current`, on another thread than its own,
  from inside one of its own coroutines (`std::exit()` in a coroutine body), or past the sixteenth pass (what is left then). Destroy a
  scheduler before its thread's listener, on its own thread. _(scheduler.h, `~CoroutineScheduler`)_
- **After a thread's `listener::current` is destroyed** (static destructors, thread_locals built before it): a wake, a
  module completion, a cleanup, a `defer()` and `listener::release()` are dropped; a coroutine frame or an io object
  destroyed there stops nothing on the freed loop; a request that needs the loop or the scheduler -- suspend, yield,
  spawn, `coro_scheduler()`, `listener::current.loop()`, `registerEvent`, `async::run()` -- stops the process on one
  named line. Do not resume a coroutine from a static destructor. An io object there may be destroyed or
  disconnected, nothing else: `disconnect()` feeds no event to the freed loop and `disconnect_now()` closes the
  connection in the call (what the destructor of a client with static storage runs at exit); starting or restarting
  a watcher (`start()`, `setTimeout()`) is not guarded. _(listener.h, the note on `current`; event/base.h)_
- **`listener::current` builds its loop on the first use that needs one;** a thread that uses nothing of qb builds
  none. _(listener.h, `_require_loop`)_
- **Time model is `std::chrono`-only on public signatures.** All timeouts/TTL/intervals/delays take
  `qb::duration` (= `std::chrono::nanoseconds`). It accepts integer durations with whole nanoseconds per tick and **rejects
  bare integers at compile time**. `qb::mono_time` (steady) is for deadlines/timers/latency, `qb::wall_time`
  (system) for dates/expiry/wire; subtracting one from the other does not compile. The event loop's timers
  run on the clock `steady_clock` reads (macOS with libc++: `CLOCK_MONOTONIC_RAW`, the `EV_MONOTONIC_CLOCK` of
  `src/qb/ev/ev.c`), so a `sleep` or `callback` of `d` never ends before `d` on `qb::mono_now()`; nor do qb-io's own
  deadlines -- `with_timeout`'s time left after `updateTimeout()` (`ev_clock_now()`) and the TCP connector's
  (`qb::mono_now()`, since Huly QB-1194): a step of the time of day moves none of them. `ev_now()` is the loop's
  time of day: never measure a span on it. The retired tokens
  `qb::Timestamp`, `qb::Duration`, `qb::TimePoint`, `to_timestamp(`, `to_time_point(` no longer exist —
  never emit them. _(time.h:8-25, aliases :96, :99, :102)_
- **`qb::string<N>` silently truncates** anything past capacity `N` (only `at()` / out-of-range
  `substr` throw). _(string.h:289)_ Its value is its `size()` characters: comparisons, searches and
  `operator<<` span that whole length, an interior `'\0'` included, as `std::string`'s do. A char
  buffer is read up to its first NUL; only `(ptr, len)` keeps interior NULs.
- **DoS bounds are enforced:** read/write buffers cap at 200 MiB (`QB_MAX_READ/WRITE_BUFFER_SIZE`), a
  message at 100 MB (`QB_MAX_MESSAGE_SIZE`); exceeding them marks the protocol `not_ok()` and closes the
  connection (a datagram object drops the datagram, 3.4, Huly QB-1381). A protocol signals unrecoverable framing errors via `not_ok()` -- from `getMessageSize()` as from
  `onMessage()`, the connection closes on the event that carried the bad bytes, after a reply already queued
  (3.3, Huly QB-293). _(config.h:251, :265, :175; protocol/base.h:659)_ A TCP or TLS session sets its own caps:
  `set_max_read_buffer_size(n)` and `set_max_write_buffer_size(n)` are public on `async::tcp::client` (3.4, Huly
  QB-86). The read cap is exact: a read takes at most the room left under it -- a cap below the 64 KiB read bucket
  still reads -- and the session is disconnected with `buffer_overflow` only by a read that finds its input buffer
  already at the cap, whether more octets or the peer's end of stream brings that read. Size it to the largest
  message the protocol frames, not to a multiple of 64 KiB; 0 reads nothing more, and ends a lingering close at the
  peer's next octet. _(src/qb/io/async/tcp/client.h:93-97; src/qb/io/stream.h:249-254)_
- **TLS is secure-by-default; prefer the value-semantic `qb::io::ssl::Context`.** `Context::client()` /
  `Context::server(cert,key).alpn({...})` — copy = share one `SSL_CTX`, **no user `SSL_CTX_free`**,
  fail-closed (`ok()`/`error()`). Hand it to `ssl::socket{ctx}` / `ssl::listener{ctx}` (or `connect()`
  auto-creates a secure client one). The auto/Context client verifies the chain + hostname, against the system's
  authorities -- since 3.4, on Windows, those Windows trusts. `client().trust(file)` ADDS yours to them on every system;
  yours alone is `Context::adopt(SSL_CTX_new(TLS_client_method()))` with `min_version()`, `trust(file)` and
  `verify(VerifyMode::peer)`. `set_insecure()`
  (before connect) disables MITM protection. Raw `create_client_context`/`create_server_context` (caller-owned,
  free with `SSL_CTX_free`) stay as an advanced escape hatch. _(ssl/context.h:157; ssl/socket.h:633-667, :104, :116)_
  `socket::set_insecure()` is declared at `ssl/socket.h:1331`.
  A certificate file is a CHAIN -- the leaf, then the intermediates a peer needs: since 3.3 every loader
  (`Context::server` / `identity`, `create_server_context`, `configure_client_certificate`) presents all it
  holds (Huly QB-611). _(ssl/context.cpp:498)_
- **A port is shared only by name (3.3): `listen(ep, qb::io::tcp::listen_options{.reuse_port = true})`.**
  _(tcp/listener.h:32-46)_ Every listener that asks shares the port and, on Linux, the kernel balances the accept
  across them -- one listener per core, each serving its own connections. Windows refuses the listen with
  `ENOPROTOOPT`, from `reuse_port` _(sys__socket.cpp:542-549)_; `socket::reuse_address` sets `SO_REUSEADDR` only.
- **OCSP goes through the Context too (3.3): `on_ocsp_staple` (server) / `on_ocsp_response` (client).** The
  client check asks every server for a staple and judges it through `OcspContext` (`response()` DER, `native()`
  for `OCSP_basic_verify`); `false` fails the handshake, an empty response means nothing was stapled. A typed
  callback and its raw setter share one OpenSSL slot (last set wins); a typed callback that throws fails closed
  instead of terminating. _(ssl/context.h:238-246, :255-266)_
- **A certificate is renewed with `listener.reload_context(ctx)` (3.3), on the thread that accepts.** The next
  accept presents it, every open connection keeps its own. Build the replacement WHOLE through `Context` (cert, key,
  ALPN, verification: what the listener's raw setters wrote into the old one does not carry over); `false` means it
  failed to load and the old certificate goes on serving. Never rewrite the served context in place through
  `native()`: copies of a `Context` share one `SSL_CTX`, possibly across cores. _(ssl/listener.h:123-151)_
  The ALPN list `set_supported_alpn_protocols` sets is the CONTEXT's, like `Context::alpn`'s (3.3, Huly QB-308):
  it stays with the context a reload leaves and serves every listener sharing it. _(ssl/listener.cpp:285)_
- **Filesystem paths are `std::filesystem::path` and resource paths self-locate.** `sys::file::open`/ctor,
  `file_to_pipe`/`pipe_to_file::open`, the SSL cert/key/CA/DH helpers (`create_server_context`,
  `load_ca_certificates`/`load_ca_directory`/`configure_mtls_server_context`/`configure_client_certificate`/`configure_dh_parameters_server`),
  UDS `connect_un`/`n_connect_un`/`listen_un`/`bind_un` (tcp/udp/ssl), `file_watcher`/`directory_watcher::start`,
  and http `listen(uri, path cert={}, path key={})` / `StaticFilesOptions::root_directory` all take `std::filesystem::path`
  (implicit from `std::string`/`const char*`, so source-compatible; Windows opens via `CreateFileW`/Unicode). SSL cert/CA/DH
  paths and http static roots resolve through `qb::io::sys::resolve_resource` — a relative path is found from the cwd **or
  the running executable's own dir** (`self_path()`/`self_dir()`), so a binary shipped next to its assets/certs runs from any
  cwd; absolute paths pass through unchanged. URL/route paths, actor event path fields, and remote/wire paths (redis
  module-load, pgsql server-side COPY) deliberately stay `std::string`. _(file.h:115, :140, :370; ssl/socket.h:116)_
- **`file_watcher`/`directory_watcher` own their watched path string.** qev's `ev_stat` stores the path
  **pointer** without copying, so the watcher keeps a `std::string _watched_path` alive for its lifetime — never
  hand `ev::stat` a temporary's `c_str()`. _(io.h:2194-2205; ev++.h:785)_
- **Reusing one io object for the next connection** (a client that is itself the io of every connection it
  opens): `disconnect()` defers `dispose()` to the watcher's next dispatch — a `start()` or `reset_io_state()`
  before it loses the disconnection, and so does a `start()` from inside `on(event::disconnected&&)` (debug
  assertions). A standalone client that needs the teardown done when it returns calls the protected
  `disconnect_now()`; `reset_for_reconnect()` clears both buffers and the protocols before the next transport is
  installed; `start()` arms writing at once when `out()` already holds data. _(io.h:5542-5607, :5086-5095, :6340-6348, :7403-7415)_
- **`clear_protocols()` from the read loop's dispatch** (a protocol's `onMessage()`, the handler it hands the message
  to, anything they call) detaches every protocol at once — `protocol()` is the `NoProtocol` sentinel, a protocol
  switched in afterwards is the active one — and destroys them once that dispatch has returned, not under the
  `onMessage()` the read loop runs -- a handler that re-arms its component (`start()`, `reset_io_state()`) included:
  since 3.4 those no longer zero the dispatch flag, which is the read pass's own --; outside it, and outside a
  `protocol_pass()`, it destroys them before it returns. Before 3.4 it destroyed on the spot, a use-after-free in the
  protocols that touch their state after their handler (qbm-http's WebSocket and HTTP/1.1, qbm-redis's; Huly QB-1278).
  Either way they end one at a time, front to back, the sentinel already active: a destructor's `switch_protocol()`
  is kept, its `clear_protocols()` joins. The component's own end is the last such clear (3.4; before, either call made
  there destroyed a protocol twice or used a freed list): what a destructor switches in then ends with it. A component
  that runs a member function of its protocol OUTSIDE the read loop (from `on(event::pending_write&&)` /
  `on(event::eos&&)`, a timer, its own interface) and lets application code be reached from it holds
  `const auto pass = this->protocol_pass();` across the call (3.4): a clear under the pass retires as under the
  dispatch, and the outermost pass ends what was retired; with no pass the clear destroys the protocol under its own
  member function. A pass does nothing else -- the component is still dispatched, its teardown is not held --, nests
  with the read loop's dispatch, and is one call's scope: never kept, never held across a suspension. Retired
  protocols end with the dispatch flag raised and no read pass on the stack: a destructor that
  calls `resume_reading()` there asks the loop for what the suspension retained, as from anywhere else, and a
  dispatch refused during the ending (the destructor ran the loop itself) is asked again once it is over.
  _(protocol.h:766-826, :678-696, :714-720; io.h:5469-5475, :2592-2594; buffered_io.h:266-268)_
  `reset_for_reconnect()`
  stays out of handlers: it empties `in()` under the dispatch. _(io.h:5440-5448, :6981-7023, :7394-7395; protocol.h:561-637)_
- **A standalone io's `dispose()` ends its transport** (Huly QB-1060, QB-1270): once the watcher is stopped, after
  `on(event::disconnected&&)` — which still sees it as the connection left it — and before `on(event::dispose&&)`.
  When the peer's EOF or a socket error ended the connection it is closed (`disconnect()` if any, then `close()`):
  no CLOSE_WAIT socket. When the object ended it (`disconnect()`, a framing error, a TLS handshake it refused, the end of
  `close_after_deliver()`) its descriptor LEAVES it for the thread's loop, which sends the FIN (the peer reads EOF
  after everything queued, nothing is reset), reads and drops what the peer still sends, and closes on the peer's
  EOF, a socket error, `linger()` (2 s; `set_linger(qb::duration)`) or about 16 MiB dropped. So `transport().is_open()` is
  false from `dispose()` on — `on(event::dispose&&)` reads no peer: read it in `on(event::disconnected&&)` — and the
  object is destroyed or reconnected at once. A size guard (`message_too_large`, `buffer_overflow`) and a
  `linger()` of zero close at once; an acceptor keeps its socket and port, a datagram object that ended itself its
  socket. Closing the
  transport again in `on(event::dispose&&)` is harmless. Install the next connection's transport once `dispose()` has
  returned. In 3.3 the half-closed descriptor stayed in the object: a peer that kept writing blocked for ever.
  _(io.h:7247-7251, :7327-7333; teardown.h:434-488, :273-279)_
- **An io object is freed in `on(event::dispose&&)` -- or, derived from `destructible_in_handlers<T>`, in any of its
  handlers** (3.4, Huly QB-1284). Freed inside another handler -- `on(message)`, `on(event::disconnected&&)`,
  `on(event::eof&&)` ... --, the frame of qb that ran the handler reads it after it returns: a use-after-free. The
  opt-in has one spelling, written by the class NAMED to qb's io template, publicly, naming itself: `class Client :
  public qb::io::use<Client>::tcp::client<>, public qb::io::async::destructible_in_handlers<Client>`
  (`<qb/io/async/destructible.h>`). A STANDALONE object only: the class named to `io<T>`,
  `tcp::client<T, Transport>`, `tcp::ssl::client<T>`, `udp::client<T>` or `udp::server<T>`. It may then be freed --
  `delete`, its owner's `reset()` -- in `on(message)`, `on(event::pending_read&&)`, `on(event::eof&&)`,
  `on(event::pending_write&&)`, `on(event::eos&&)`, `on(event::disconnected&&)`, `on(event::dispose&&)`, its own
  `with_timeout` timer, and anything they call: it then gets no later handler of that dispatch, no
  `on(event::disconnected&&)`, no `on(event::dispose&&)`, no close after its peer (its destructor stops the watcher
  and closes the socket). So may the code of yours qb runs for it: the destructor of a protocol qb ends -- those a
  dispatch retired, those `clear_protocols()` or `reset_for_reconnect()` ends, those the end of a `protocol_pass()`
  ends --, and what a call held under a `protocol_pass()` runs (the pass of such an object is a frame too). A
  protocol's constructor, `getMessageSize()`, `reset()` and `not_ok()` must destroy nothing: qb reads the object after
  them. The TLS context callbacks `on_verify`, `on_keylog` and `on_sni` must keep the object alive until the TLS
  library returns. Frames and protocol passes must end in reverse order, checked in debug builds on a live object.
  A handler -- a teardown hook included -- that throws after it freed its object is logged "its object was
  destroyed by it". Any other spelling is a COMPILE ERROR, never an opt-in that is ignored: a private or protected
  base; the base on a class DERIVED from the one named to qb's template (`class Leaf : public Client, public
  destructible_in_handlers<Leaf>` -- `Leaf` inherits the non-virtual opt-in shown above. A virtual base works for
  `Client` itself, but `Leaf` cannot construct that virtual base because only `Client` has access); the base on an `input<>`, an `output<>`, a `buffered_io<>`, a file watcher or a mixin; on a server's
  session; naming another class (`destructible_in_handlers<Other>`) or reached through a class template of your own --
  only `T` constructs `destructible_in_handlers<T>`, so an opted-in aggregate is written `Client c;`,
  not `Client c{};`; `detail::handler_destructible`, its base, derived from directly -- only
  `destructible_in_handlers<T>` constructs it. A function of its own that calls `disconnect_now()` holds a `frame`
  (`const frame scope{*this};`, the base's nested type) and reads `scope.destroyed()` before it touches the object
  again. A protocol of your own ends `onMessage()` with the handler's call. qb's client templates do not derive from
  it (the opt-in is per type): it costs the object a pointer, a dispatch one frame, a message one test, a notification
  handler the class declares one more, and where protocols end a test after each destructor. A QUIC endpoint destroyed
  under its own frames STOPS the process instead.
  _(destructible.h:478-503, :254-298; io.h:601, :6881, :7242)_
- **A socket the loop is closing after its peer is that thread's** (Huly QB-1270): a blocking `async::run()` returns
  when the last one is gone — up to `linger()` later against a silent peer, at once when the peer closes or
  `linger()` is zero; an engine never waits (its cores stop, the sockets close with them). The bound runs on the
  loop: a thread that stops running it keeps the descriptor until a pass, `listener::clear()` or its end. At most 64
  per loop (one more closes the oldest that ended by a TLS alert, else the oldest), 16 MiB read per socket (a standalone object's `close_after_deliver()` included); a TCP connect or `accept()` refused for lack of
  descriptors (`EMFILE`, `ENFILE`) closes them all and is made again (not an `accept()` on macOS, which has dropped
  the refused connection: its error is returned). A TLS socket detaches its `SSL` object from the
  descriptor it gives away: a `write()` on the transport afterwards fails. To let a peer that is STILL SENDING read
  your last bytes, a session calls `close_after_deliver()` (time-bounded only); `disconnect()` is the abort.
  _(lingering_close.h:63, :85; lingering_close.cpp:46, :58; socket.cpp:1441-1448)_
- **A TLS failure is told in `event::disconnected`, never a clean end** (3.4, Huly QB-1284), with the error of the call
  that failed -- never a teardown call's: a handshake that failed (a certificate refused, an alert), a fatal alert the
  peer sent, a record refused, an `SSL_ERROR_SYSCALL` with no system error set -- `error_code` OpenSSL's first queued
  error in `qb::io::ssl::openssl_category()` (nothing queued: `unspecified_system_error`), its reason in `message` ("certificate
  verify failed: self-signed certificate") --; a stream ended WITHOUT the peer's `close_notify`:
  `qb::io::ssl::error::stream_truncated`, "unexpected eof while reading"; a handshake the peer ended properly before it
  completed (its `close_notify`, or its FIN under `SSL_OP_IGNORE_UNEXPECTED_EOF`): `handshake_not_completed`; a
  handshake, read or write OpenSSL suspended for a callback qb never resumes: `unexpected_result`; a TLS setup refused
  before any handshake (a Context not ok, a setting OpenSSL refused with no reason queued): `setup_failed`. A reset tells
  ECONNRESET, inside the handshake too. 3.3 told each reason 0, no error, or a teardown's ENOTCONN. The peer's
  `close_notify` (`SSL_ERROR_ZERO_RETURN`) is the one clean end of an established stream. `qb::io::ssl::error` is a
  SCOPED enumeration: compare `event.error_code == qb::io::ssl::error::stream_truncated`, never `event.reason` with it.
  A server sees it first: plain HTTP on its TLS port ("qb.ssl" "http request"), a health check that connects and sends a
  FIN, a client gone without `close_notify` (`stream_truncated`) -- nothing to recover, the peer left. An alert's text
  differs by OpenSSL version: compare the code. qb-io tells, the protocol decides: tolerate a truncation where your
  framing says the message is whole (a length you read), refuse it for a close-delimited one (RFC 9112 9.8); an
  `SSL_OP_IGNORE_UNEXPECTED_EOF` set on your context makes it the clean end you asked for. Told where a call's own error
  is told -- never for a lingering `close_after_deliver()` or an end a reason made. A transport of your own that holds
  the TLS socket as a member forwards the record by three members, `using tls_failure_type = qb::io::ssl::error;`,
  `tls_failure()` and `tls_failure_message()`; without the first the two others are not called and it is told
  `std::errc::protocol_error` (generic). One derived from `ssl::socket` needs none. After a
  TLS failure `system_error()` answers the marker `qb::io::ssl::failure_marker`: read the event's `error_code`. A
  connect that fails hands its callback a socket never open that carries the record, the thread's error the connect's
  own; `co_await tcp::connect()` resumes empty, its awaiter's `error()` / `message()` saying why -- `message()` is
  OpenSSL's reason, or on POSIX the resolver's sentence, and empty for a system code, which every resolver answer is on
  Windows: `error().message()` reads one on every platform. Names: Boost.Asio's
  (`boost::asio::ssl::error`), `handshake_not_completed` qb's. _(ssl/error.h, the enum `error`; teardown.h,
  `disconnected_of`; ssl/socket.h, `tls_failure`; tcp/connector.h, `deliver_failed`)_
- **A side that ends a connection by a TLS alert lets its peer read it** (3.4, Huly QB-1414, QB-1426): a server that
  refuses its client, a client that refuses the server's certificate, either side on a TLS error after the handshake. It
  shuts its sending side alone, drops what the peer sent, and its io object gives the descriptor to the loop as
  `disconnect()` does (the peer's EOF, `linger()`, about 16 MiB, 64 per loop shared with every other close, the first to yield
  there); a session is released at once, and a `linger()` of zero closes at once. A connector, STARTTLS too: 2 s at most,
  its completion at once, once, with the same error; a blocking `async::run()` returns when that descriptor is closed. A
  socket driven by hand waits for nothing: `close()` it. The PEER's alert, or an error after this side's
  `close_notify`, closes at once.
  _(ssl/socket.cpp, `leave_by_alert_`, `its_alert_is_the_last_word_`; teardown.h, `ended_by_alert`; tcp/connector.h, `end_connection`)_
- **A TLS connection this side ends sends `close_notify` before the FIN and never waits for the peer's** (3.4,
  Huly QB-1270): one alert, one write on a non-blocking socket, on every own-ended close whose output was written --
  a standalone object's `dispose()` (before the descriptor goes to the loop), a session's `disconnect()`, its
  lingering `close_after_deliver()` (after the delivered bytes, before the half-close; the peer's own alert then ends
  the linger; output published to it afterwards fails its write and the session is released at once), a `linger()` of
  zero or a size guard (the alert, then closed at once), the destructor of a stream with nothing left to write, a direct
  `ssl::socket::disconnect()`. A peer that ended the session first with its own `close_notify` is answered with this
  side's (RFC 8446 6.1); its bare EOF -- a fatal error for OpenSSL 3 and 4, which writes the fatal alert the error calls for --
  gets no `close_notify`, and a reset nothing at all: the socket records its end when it reads or writes one, and writes
  nothing more into that connection. OpenSSL 4 ends the session itself on a socket error met by a receive or by a
  write of application data, an `ENOBUFS` write qb-io would make again included: `read()` / `write()` then report that
  `EINTR` / `ENOBUFS` as `ECONNABORTED` and the connection ends there, cut (OpenSSL 3 lets the call made again go on,
  and so does OpenSSL 4 for an error met by a handshake message's write -- a KeyUpdate answer, a renegotiation's
  ClientHello: OpenSSL's state decides, not its version). NOT before the
  handshake, after a fatal TLS error, or with output still queued, whoever ended the connection -- a stream closed or
  destroyed with output queued, and a session extracted with output queued (`mark_cut()`: the stream goes on, its end
  says nothing), included (`pendingWrite() != 0`, read before
  `on(event::disconnected&&)` runs and again after it -- emptying the queue in that hook, or closing the transport
  there, does not make the stream whole): it is dropped, the stream is cut, and the alert would call a truncated
  message whole. To abandon a message of your own half-way, call `transport().quiet_shutdown()` before
  `disconnect()`: the io object knows what it queued, not what you still meant to send. A socket that cannot
  take the alert is closed without it. An OpenSSL peer reads `SSL_ERROR_ZERO_RETURN` where 3.3 gave it
  `SSL_R_UNEXPECTED_EOF_WHILE_READING`. `ssl::socket::close_notify()` sends it alone, `quiet_shutdown()` ends the
  session without it; a session saved with `get_session()` resumes after either side closed (it did not once its
  connection was closed, through 3.3). Kernel TLS: never enabled by qb; with it the loop would not read the
  descriptor raw -- close at once (`set_linger(qb::duration::zero())`). A close at once closes with whatever the peer
  sent unread -- a reset --, and right after its handshake a TLS 1.3 client has its server's session tickets unread
  until a dispatch reads them. A client that wants its FIN: against a linger of zero it keeps a non-zero one or reads
  once first (a first message of its server); a size guard closes at once whatever the linger (`close_bound()`) --
  after `buffer_overflow` (a write) it reads once first, after `message_too_large` the rest of the oversized message
  is unread and the close resets whatever it does; and it is not destroyed while connected -- `disconnect()`, then a
  loop pass, which hands the descriptor to the loop, before the object dies.
  _(teardown.h:292, :463-469, :361-365, :329-334; io.h:4899-4903, :7251; ssl/socket.cpp:1382-1421, :1426-1436)_
- **A handler that closes its object's transport ends the object** (since 3.4, Huly QB-1424). `close()` or
  `transport().close()` in `on(message)`, `on(pending_read)`, `on(eof)`, `on(pending_write)`, `on(eos)` or the
  `with_timeout` timer: `on(event::disconnected&&)` once as the handler returns, reason `user_initiated`, no error; what
  was queued is dropped, and a message that waited behind reaches no handler. An object on two io bases is told on each.
  Prefer `disconnect()`, which closes after the peer. `stop()` first lets the transport go in silence, what was queued
  with it; a handler that connects again calls `start()`. From anywhere else -- an actor's event, another object's
  handler -- closing the transport tells the object nothing: call `disconnect()`.
- **A server's session that ends its own connection (`disconnect()`, a framing error) is released at once and closed
  after its peer too** (Huly QB-1270): disposed at the next dispatch, its watcher stopped (a disposed session somebody still holds — `server.session(id)`
  — is no longer dispatched on every pass), and, when everything it had queued was written, its descriptor given to
  the loop: a peer still sending reads the session's last bytes, not a reset. With output still QUEUED the socket
  closes with the session and what was queued is dropped (resources win over delivery; `close_after_deliver()` is the
  path that waits); so does a session a size guard ended, one that lingered, one with `linger()` zero. The server's
  `disconnected(id)` override finds a handed-over session's transport closed: read the peer in `on(event::disconnected&&)`.
  That override calls the registry's own at its end; one that throws first is logged, and the registry takes the session
  that ended out itself (3.4, Huly QB-1352).
  _(io.h:7287-7323)_
- **A server's session closes after its peer** (Huly QB-1089): once its `close_after_deliver()` output is
  delivered and `event::eos` reported, it shuts its sending side down (`begin_linger()`, io.h:4892-4917, from :4973-4975),
  then reads and drops what the peer still sends (`linger_read()`, io.h:4989-5004, from :7110-7114) until the peer
  closes, the socket fails, or `linger()` elapses (2 s; `set_linger(qb::duration)`, zero closes at once); only then
  does `dispose()` run. A session whose read cap is 0 drains nothing: its linger ends at the peer's next octet. Closing at once reset a peer still sending — its send failed, and on Windows the reset
  dropped the answer it had not read. `lingering()` says a session is closing (never open work); `disconnect()`
  still aborts at once; a server's teardown destroys a lingering session without waiting; `extractSession()` takes
  one out of it once its `on(event::extracted&&)` has returned (`cancel_linger()`, io_handler.h:245-246). Bounded in time alone: it is what lets a peer that
  is still sending read the answer.
- **Suspend the reading instead of queueing what you cannot take yet (3.4, Huly QB-1270).** `pause_reading()` in the
  handler of a message makes it the last of its read pass -- consumed whole, the rest of what one read brought stays
  in the input buffer -- and from anywhere else no message is delivered from then on. Readability is not watched, so
  the peer is slowed down by its own transport; writing goes on. `resume_reading()` hands what was retained to the
  protocol FROM THE LOOP (never from inside the call), then reads again; a peer's end is seen after it, once. The
  usual shape is one request at a time: pause in the handler, resume in `on(event::eos&&)` once the answer has left.
  A suspension lasts until the resume or the end of the connection (`dispose()`, `reset_io_state()`,
  `reset_for_reconnect()`); `start()` neither makes nor ends one, so a pause made in a session's constructor holds and
  a `stop()` / `start()` leaves it. `ready_to_read()` has no effect under it, `close_after_deliver()` and its
  lingering close go through it, and a peer that closes is learned of at the next write or at the resume (bound that
  with an inactivity timeout). A resume asks for a dispatch only for input the protocol has not seen: after an
  incomplete message it calls no handler, so `on(event::pending_read&&)` may pause and resume. Over TLS a handshake
  under way is still read, what those reads bring of the application's retained up to the read cap; nothing else is
  read, whatever the component writes. `async::io` and `async::input`, stream transports only: the calls do
  not compile on a datagram transport. A server is an `input<>` whose read accepts: suspended, it accepts nothing
  and the connections wait in the listen backlog. `stop()` is another thing -- it stops the watcher whole.
  _(io.h:5672-5678, :5692-5699, :6508-6523, :6918-6937, :5271-5306, :5210-5227, :5615-5616, :7280-7283, :5175-5177)_
- **An optional I/O handler the detection cannot see is never called — silently.** `disconnected`, `eos`,
  `pending_read`, `dispose`, ... are dispatched under `if constexpr (qb::has_on<D, Evt>)`: it probes an RVALUE, so
  take `on(Evt&&)` or `on(Evt const&)`, never `on(Evt&)`; and it is access-checked inside the `has_method_on` struct,
  so a private or protected handler needs `friend struct has_method_on<Self, void, Evt>;` — befriending the base that
  dispatches is NOT enough. `qb::has_own_on` (acceptor, `tcp::server`) reads the same struct (`_qb_detect_own`). _(type_traits.h:744-753, :920)_
- **A teardown hook that throws is contained, and the teardown still completes.** `dispose()` runs
  `on(event::disconnected&&)` and `on(event::dispose&&)` through `detail::run_teardown_hook`: the exception is logged
  (WARN, with `what()`), then the watcher is stopped or the session handed back to its server. Throwing from them
  signals nothing; an acceptor without its own `on(event::disconnected&&)` logs a CRIT line (Huly QB-256). _(teardown.h:66)_
- **A handler that throws never terminates the process: a connection ends with `disconnect_reason::handler_error`
  (`-4`), an object that serves many peers drops what the throw concerned and goes on (Huly QB-1283).** The frame
  that calls the handler contains what it throws (`detail::run_session_handler`, `detail::end_on_handler_exception`)
  and logs it at WARN with `what()`. A connection -- a session, a standalone stream client, a QUIC stream session --
  whose `on(message)` (through any protocol whose `onMessage()` is not `noexcept`: `IProtocol::onMessage()` is not, nor
  the shipped protocols'), `on(pending_read)`, `on(eof)`, `on(pending_write)`, `on(eos)` or own `with_timeout`
  `on(event::timer&)` throws ends exactly as if the handler had called `disconnect(handler_error)` where it threw -- an
  end the handler made before it threw keeps its reason --: no further message, nothing more published, the frame's write pass sends what the socket takes of the queued output and
  the rest is dropped, a notification that frame owes may still come, then `on(event::disconnected&&)` reads the
  reason. A datagram object (`udp::server`: one socket for every peer) drops the rest of that datagram and goes on; a
  `file_watcher` skips the message and reads on; an acceptor logs and goes on listening -- its own timer too, armed
  again -- and closes a connection its handler did not take (it leaked); which objects go on is declared by the
  transport (`has_reset_on_pending_read`, `accepts_connections`). A QUIC endpoint HOLDS what every dispatch of
  its own throws -- its handlers, a failed transport's close, the reap -- delivers its whole batch (what a failed
  transport leaves of it excepted) and finishes the
  call's own work, then the first exception goes on from its OUTERMOST call (`endpoint::call_scope`): a send, a reset,
  a `poll()` of the program hears it, a call made under a handler never does, the loop's listener contains it -- an
  actor calling an endpoint can hear there what an unrelated handler threw (catch it, or qb-core's fail-stop stops
  the core); an `on(StreamSession&)` or a stream session's constructor that throws refuses that admission; a QUIC stream
  session that ended is disposed of at its next hand-over, its queued output dropped, its stream reset and remembered as ended (`__is_ended_stream__()`):
  later data dropped and given back to the peer's credit, as is its unread input; one its own protocol ends
  (`close_after_deliver()`, `protocol_error`) delivers, then finishes its stream (FIN, none on a peer's unidirectional
  stream), and the peer's next data stops it (`STOP_SENDING`). A server's `on(Session&)` hook that throws ends that
  session and `registerSession()` returns `nullptr`. A protocol you write: declare its `onMessage()`
  without `noexcept`, or a throw in it still terminates. A JSON handler's exception is no longer reported as a protocol
  error. _(teardown.h:131-168, :218-253; io.h:3095-3112, :249-258, :601-653; protocol/accept.h:119-130;
  event/disconnected.h:51-57; quic/endpoint.h:395-472; quic/io_handler.h:947-1036)_
- **Server bind is exclusive on Windows.** `socket::pserve` sets `SO_EXCLUSIVEADDRUSE` on Windows (`#ifdef _WIN32`)
  so an in-use bind fails fast with `WSAEADDRINUSE` and no other process can hijack/shadow the port; POSIX keeps
  `SO_REUSEADDR` (TIME_WAIT rebind). _(sys__socket.cpp:510-531)_
- **`compression.h` hard-`#error`s without `QB_HAS_COMPRESSION`; `crypto.h` does not — its OpenSSL gate is
  per-member.** Including `crypto.h` in a no-SSL build compiles: `qb::crypto` still declares everything that
  needs no OpenSSL (the hex codec the pgsql `bytea` wire format depends on), and the OpenSSL-only members are
  removed from the class, so misuse fails at the **call site** (`no member named 'md5' in 'qb::crypto'`) rather
  than at the `#include`. _(crypto.h:33-44; compression.h:40-42)_ These are the compile-time flags the headers gate on; the `QB_WITH_SSL`/`QB_WITH_COMPRESSION`
  CMake options, when enabled, define the `QB_HAS_SSL`/`QB_HAS_COMPRESSION` macros. AEAD `decrypt`/`verify_token`
  return empty on auth failure — treat empty as rejection, never as "decrypted to nothing"; `decrypt_with_metadata`
  is the one that tells them apart (`nullopt` = rejected, an engaged empty vector = an empty plaintext). No memory to
  judge is no rejection: these two and `jwt::verify` then throw `std::bad_alloc` -- the server's error, never "bad token".
  No length
  is handed to OpenSSL's `int` parameters unchecked: buffers past INT_MAX are processed in chunks (crypto.h:105-116),
  an unsplittable length throws `std::length_error` (crypto.h:122-127; Huly QB-973).
  The AEAD declarations above are in `crypto.h:675-677` and `crypto.h:917-924`.

## Build / integration

C++20/23, CMake ≥ 3.24. Embed with `add_subdirectory(qb)` then
`target_link_libraries(app PRIVATE qb::core qb::io)`, or `find_package(qb CONFIG REQUIRED)`. Optional
features default ON and self-disable if their system dep is missing: `QB_WITH_SSL` (OpenSSL, gates crypto/TLS),
`QB_WITH_COMPRESSION` (zlib), `QB_WITH_QUIC=AUTO` (ngtcp2, needs SSL; off with a warning when libngtcp2 links another
OpenSSL major than qb's libssl or libcrypto -- re-checked at the next build after a package update, and at an installed
QUIC build's `find_package(qb)`, which then reports qb not found, as for an OpenSSL of another major than qb's: Huly QB-1256 -- and as for a libngtcp2 older than the release qb was built against or of another major (within one major it runs no binary built against a newer release): Huly QB-1284); an OpenSSL (off Windows), libngtcp2 (one QUIC linked, or in a build directory QB-1185's code configured), Argon2, zlib, zstd or brotli this build directory found and later lost is searched again and, found nowhere, stops the configure, naming it, rather than build without it
(Huly QB-1185, QB-1192; with compression on, a zlib is built from source instead under `QB_DEPS_FETCH_FALLBACK` without `QB_INSTALL`, or taken from a parent's `ZLIB::ZLIB`; a search turned off with `CMAKE_DISABLE_FIND_PACKAGE_<Package>` is as a package never found, so stops nothing but a codec still asked for; only paths a search recorded are searched again, so a build directory configured before QB-1185/QB-1192 keeps its paths until `--fresh`), and so do OpenSSL headers, libssl and libcrypto of two majors (a cache
cleared in part; Linux and macOS, QUIC or not: remove the three `OPENSSL_*` entries or `--fresh`, Huly QB-1190), and so does an OpenSSL older than 3.0, LibreSSL included, naming the version, the paths and the remedy (Huly QB-1213), or one whose `opensslv.h`, two levels of relative includes deep, carries no version (BoringSSL's), an older one, or BoringSSL's or AWS-LC's marker (Huly QB-1262; a file not read decides nothing and is named). The consumer of an installed qb gets the lost-library searches from `find_package(qb)`, not the QB-1190 refusal: a library lost and found nowhere else is the reason it reports qb not found (Huly QB-1201). Opt-in, OFF by default and a configure error when
asked for without the library: `QB_WITH_ZSTD` / `QB_WITH_BROTLI` (3.3; read `QB_HAS_ZSTD` / `QB_HAS_BROTLI`). libev and stduuid are bundled.
When qb is embedded, those resolved `QB_HAS_*` answers reach the parent after
`add_subdirectory(qb)`; a parent `qb_add_executable(... REQUIRES zstd)` or
`REQUIRES brotli` creates its target only when that codec was built.
qbm modules are **compiled libraries** (not header-only): HTTP/1.1 + HTTP/2 + HTTP/3 + WebSocket as `qbm::http`,
PostgreSQL as `qbm::pgsql`, Redis as `qbm::redis`. WebSocket lives inside qbm-http (`qb::http::ws`); there is no
separate ws module. Load them with `qb_load_modules("${CMAKE_CURRENT_SOURCE_DIR}/qbm")` then
`target_link_libraries(app PRIVATE qbm::http)` (HTTP/2/HTTPS/WSS/JWT need `QB_HAS_SSL`, HTTP/3 needs `QBM_HTTP_HAS_HTTP3`).
