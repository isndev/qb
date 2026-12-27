# The threading model

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported) @ 4816de9

qb runs one `VirtualCore` worker thread per engine core, each owning its actors and draining a private lock-free mailbox, so the only genuinely multi-threaded surface is the message-passing layer between cores.

**Prerequisites:** [Concurrency in qb](./concurrency.md), [The actor model](./actor_model.md) — **See also:** [The event system](./event_system.md), [The engine](../4_qb_core/engine.md), [Concurrency primitives](../0_foundations/concurrency_primitives.md), [Core invariants](../7_reference/core_invariants.md)

## Summary

The qb engine is a fixed set of worker threads. [`qb::Main`](../4_qb_core/engine.md) (aliased `qb::engine`) spawns one [`qb::VirtualCore`](../4_qb_core/engine.md) per configured core, each running in its own `qb::jthread` (`std::jthread` when the standard library provides it, qb's C++20 fallback otherwise). A `VirtualCore` owns a set of actors, runs a single event loop over them, and exchanges cross-core events through a per-core lock-free mailbox.

This page describes the mechanism: how a `VirtualCore` maps to a thread, how to pin that thread to a CPU with `CoreInitializer::setAffinity`, how cross-core events move over multi-producer/single-consumer (MPSC) queues, and how the idle-latency knob (`setLatency`, a [`qb::duration`](../7_reference/api_overview.md)) trades CPU for wake-up responsiveness. It then states precisely what is real multithreading versus single-thread-per-core.

The *programming model* that follows from this design — actors that need no locks because their state is reachable from one thread only — is owned by [Concurrency in qb](./concurrency.md). This page covers the runtime that makes that model true.

## Concepts

### VirtualCore: one worker thread, pinned by intent

A `VirtualCore` is a worker thread that owns a set of actors and runs the event loop dispatching their events, callbacks, and inter-core message flushing. The engine starts one `qb::jthread` per configured core (`src/qb/core/Main.cpp:876-883`); with `start(false)` the calling thread runs the last core in the engine's internal registration order (unspecified; do not rely on which core) instead of a new one being spawned (`src/qb/core/Main.cpp:900-912`).

A `VirtualCore` is identified by a logical [`CoreId`](../7_reference/glossary.md) — `using CoreId = uint16_t` (`src/qb/core/ActorId.h:55`). Logical core ids are an engine-internal numbering chosen by you when you call `engine.core(id)`; they are *not* required to equal physical CPU numbers. The upper bound is `qb::MaxCores == 256` (`src/qb/core/ActorId.h:86`); `engine.core(index)` throws `std::range_error` for `index >= MaxCores` (`src/qb/core/Main.cpp:977-978`).

An actor is strictly thread-affine to the `VirtualCore` that created it: it never migrates to another thread for its entire lifetime. This is the invariant that lets actor state be lock-free (`src/qb/core/Actor.h:338-345`). The full set of consequences — single-writer state, sequential event handling, no mutexes — is covered in [Concurrency in qb](./concurrency.md).

### CPU affinity: placed in the inherited mask, best-effort

`CoreInitializer::setAffinity(CoreIdSet const &)` requests that the `VirtualCore` thread be pinned to a set of CPUs (`src/qb/core/Main.h:293`). The pin is applied when the core starts, on its own thread, inside `VirtualCore::__init__` (`src/qb/core/VirtualCore.cpp:718`), through `qb::detail::pin_current_thread` (`src/qb/io/cpu.cpp:643`): `pthread_setaffinity_np` on Linux, `SetThreadAffinityMask` on MSVC Windows, a `THREAD_AFFINITY_POLICY` tag on macOS.

What a core is pinned to is decided just before, from the mask its thread inherited (`src/qb/core/Main.cpp:600`), by `qb::detail::place_thread` (`src/qb/system/cpu.h:279`). That mask is `qb::detail::inherited_cpus()` (`src/qb/system/cpu.h:227`), read once by `Main::start()` for every core (Huly QB-1111): on Linux the affinity mask of the thread that called `Main::start()` — what `taskset`, a cgroup cpuset or the program's own `sched_setaffinity` set, and what every core thread starts with — and on Windows the process's mask (`start /affinity`, a job object). Since 3.3 (Huly QB-1081):

- **By default** — no `setAffinity` — core `i` is pinned to the `i`-th CPU of that mask: core 0 to the first CPU the process may run on, core 1 to the second. A core the mask has no CPU for is not pinned and runs on the whole mask. On a host that restricts nothing that is CPU `i`, as before; under `taskset -c 4-7` core 0 takes CPU 4. Through 3.2 core `i` was pinned to CPU `i` whatever the mask: on Linux it left a `taskset` and failed with `EINVAL` outside a cpuset, and on Windows a pin outside the process mask was refused, leaving the core on the whole mask.
- **An explicit set** keeps the CPUs of the mask it names; a CPU outside is left out and logged, and a set with none inside pins nothing. A deployment's restriction is never widened by the program it restricts — the rule a Linux cpuset and Windows' process mask already enforce.
- Any `CoreId >= qb::MaxCores` is filtered out of an explicit set, including the `qb::NoAffinity` sentinel (`src/qb/core/Main.cpp:603-605`). `qb::NoAffinity == std::numeric_limits<CoreId>::max()` (`src/qb/core/Main.h:115`), so passing `CoreIdSet{qb::NoAffinity}` is a well-defined "let the OS schedule this thread" with no pinning performed.
- A core left with nothing to pin — an empty or all-filtered explicit set, a default core past the mask's end — makes no affinity call at all (`src/qb/io/cpu.cpp:644-645`).

Affinity is best-effort by design: a refused pin only logs a warning and never fails core initialization (`src/qb/core/VirtualCore.cpp:723-724`). On Windows built with a GNU compiler, affinity is not applied (`#warning` at `src/qb/io/cpu.cpp:685`). And on macOS "best-effort" is sharper than it sounds: a Mac has no affinity mask, so a default core asks for tag `i` as before, and the `thread_policy_set` tag is a hint that Apple Silicon answers with `KERN_NOT_SUPPORTED`, deliberately taken as success (`src/qb/io/cpu.cpp:673`) — so the call returns and nothing is pinned. Do not infer placement from a call that returned; ask `qb::CPU::ThreadPinningSupported()` (`src/qb/system/cpu.h:197`). [The engine](../4_qb_core/engine.md#affinity-is-a-request-and-on-macos-it-is-a-different-request) has the full account.

### Per-core mailboxes and inter-core MPSC delivery

Each `VirtualCore` consumes from exactly one inbound mailbox. A `Mailbox` is a multi-producer/single-consumer lock-free ring buffer of `EventBucket` slots (`src/qb/core/Main.h:513`), a `qb::lockfree::mpsc::block_ringbuffer` (`src/qb/system/lockfree/mpsc.h:864-865`). All mailboxes are owned by an internal `SharedCoreCommunication` instance held by `qb::Main` (`src/qb/core/Main.h:444`). The MPSC shape is the crux of the threading model: many sender cores enqueue into a mailbox, but only the owning `VirtualCore` ever dequeues from it. A mailbox has one 64 KiB ring per core of the engine, every one constructed without its slot array in `Main::start()` (since 3.3): a page each, its slot pages written as events land, so two cores that never talk cost each other a page, not a ring — on Windows a page committed in a reserved block, the ring's slots committed by that core's first event to this one (`src/qb/system/lockfree/mpsc.h:910-928`).

Cross-core routing is O(1). The engine wraps the configured `CoreIdSet` in an internal `CoreSet`, which precomputes a dense, zero-based index for each logical `CoreId` so an event's destination core resolves to a mailbox slot without a hash lookup (`src/qb/core/CoreSet.h:50-55`). Application code does not touch the internal `CoreSet` directly; to query which cores an actor can reach, call `Actor::getCoreSet()`, which returns a `const CoreIdSet&` (the user-facing bitset, not the internal `CoreSet`) (`src/qb/core/Actor.h:786`).

Within one iteration, a `VirtualCore` flushes its outbound events to peer mailboxes (`__flush_all__`) and then drains its own inbound mailbox (`__receive__`) (`src/qb/core/VirtualCore.cpp:1142-1144`). Outbound flushing is bounded so it cannot deadlock against a full peer mailbox: QoS-guaranteed events take a partial flush at once when the peer is stalled and the core has inbound work of its own, and a spin-then-yield backoff before it otherwise, and best-effort (QoS-0) events are dropped after a single failed `try_send` (`src/qb/core/VirtualCore.cpp:2288-2393`). A single event spanning more `EventBucket` slots than the ring holds is a different case entirely — the destination's batched, all-or-nothing `enqueue` of `event.bucket_size` buckets fails no matter how much the peer drains (`src/qb/core/Main.cpp:337`), so retrying could never converge. The flush therefore recognises it as permanently unsendable rather than backpressured: it logs at `LOG_CRIT`, reports an `oversize` dead letter, disposes the event and drops it, and goes on with the rest of the pipe at the next pass (`src/qb/core/VirtualCore.cpp:668-681`). The ring capacity is `MaxRingEvents == std::numeric_limits<uint16_t>::max() / QB_LOCKFREE_EVENT_BUCKET_BYTES` (`src/qb/core/Main.h:447`). The inter-core flush and deadlock-recovery rules are consolidated in [Core invariants](../7_reference/core_invariants.md).

### Placement is a decision, and the core crossing is its cost

An actor lives on the `VirtualCore` where it was created, for its whole life: qb has no migration
and no work-stealing, so `addActor<T>(core, …)` — or which core's `addRefActor` built a child — is a
topology decision that the framework never revisits. What it decides is how often events cross a
core, and that crossing is the expensive part of a hop: on the Savina `thread-ring` shape, a ring of
actors spread `i % cores` crosses a core on every hop and measured 112 ns a hop on two cores against
39 on one (3.2.0, measured at its release candidate, g++-14 on WSL2; 154 against 45 on MSVC; 3.1.0 read 169 against
55), while a framework that runs the receiver on the sender's worker measures the same at one core and
two. Put the actors that talk to each other most on
the **same** core, and spread work across cores by traffic partition — a pipeline stage, a shard of
keys, a group of connections — rather than by actor count. (Measured in the qb-vs-others benchmark, TUNING guide
§9.4 and its `results/*/qb-branch-develop/` grids, Huly QB-48; a migration policy is an open 4.0 question, not a 3.2 promise.)

### Engine latency: busy-spin versus parked-idle

The idle latency of a core is a `qb::duration` (`std::chrono::nanoseconds`; see [the time vocabulary](../7_reference/api_overview.md)). It controls what a `VirtualCore` does when its event loop finds no work.

- `setLatency(qb::duration::zero())` — the default — puts the core in busy-spin low-latency mode: the loop never blocks and the thread holds its CPU at 100% to react with minimal delay (`src/qb/core/Main.h:301-302`).
- `setLatency(d)` with `d > 0` lets the core park for up to `d` when idle, a second at most per park since 3.4 (Huly QB-1227: `Main::stop()` wakes no parked core, so it lands within that second; less when a timed request's deadline is nearer: the deadline bounds the park) — inside its io loop when it owns active qb-io watchers, so io readiness and io timers still wake it at poll latency, on a `std::condition_variable` when it owns none (`src/qb/core/Main.h:303-318`, mailbox `wait()` at `src/qb/core/Main.h:557-567`, `wait(listener &)` at `src/qb/core/Main.h:608-623`). A peer enqueuing an event calls `notify()` to wake it either way. This trades worst-case wake-up latency for lower CPU — and the wait is only as fine as the platform's: an idle core asked for 100 µs wakes every ~1.4–1.5 ms on Windows through either park (both waits take whole milliseconds there, and the kernel coalesces on top; `setLatency(1us)` and `setLatency(1ms)` sleep the same) and every ~163 µs on Linux 5.11 or newer (the 50 µs timer slack plus a pass, the loop park through `epoll_pwait2`). On macOS, a background process can wait longer on the mailbox. See the [performance tuning guide](../6_guides/performance_tuning.md#event-loop-idle-latency).
- `setIdleSpin(f)` — default `kDefaultIdleSpin`, 50 µs (`src/qb/core/Main.h:421`) — is how long such a core keeps polling after its last activity before it takes that park (`src/qb/core/Main.h:335`). Meaningless at latency zero. Read it as a **policy**: a core that really sleeps pays what the OS charges to wake it — ~10.6 µs on Windows, ~25 µs under WSL2's hypervisor, a few µs on native Linux, for qb as for every framework (measured in the qb-vs-others benchmark, TUNING guide §8.2) — and the floor decides how long the core keeps polling before it takes that sleep, so that a gap shorter than the floor never pays the wake and a longer one pays it once. Raise it to trade idle CPU for wake latency, lower it to trade the other way.

```mermaid
flowchart TB
    Loop["VirtualCore loop iteration"] --> W{"work ready?<br/>events · I/O"}
    W -- yes --> P["process it · clear the idle stamp"] --> Loop
    W -- no --> L{"setLatency == 0?"}
    L -- "yes · default" --> Loop
    L -- "no · d > 0" --> S{"idle for setIdleSpin yet?"}
    S -- "no · keep polling" --> Loop
    S -- yes --> Park["park up to d: inside the io loop when it has work,<br/>else on the mailbox's condition_variable<br/>peer notify() wakes it"] --> Loop
```

The loop does not park the instant it goes idle. The first pass that moved no event and left nothing in the core's own pipe stamps `_idle_since`; the core keeps polling the lock-free fast path until `setIdleSpin` has elapsed since that stamp, and only then parks — `_mail_box.wait(loop)` inside its io loop when that loop has work, `_mail_box.wait()` on the mailbox condition variable otherwise (`src/qb/core/VirtualCore.cpp:1196-1222`). The floor is time, not an event count: a request/response exchange whose reply lands a few hundred nanoseconds after the request left stays on the polling path instead of paying an OS park and wake on every hop, and a genuinely idle core still parks within ~50 µs. When latency is zero the core never parks, but its idle pass still makes the same ordered read of the CPU counter (`lfence; rdtsc`, one per idle pass): measured on i9-12900K, that serialized read is what paces the idle poll of the peer rings — an unpaced idle pass made the cross-core spin exchange 25 % slower (the loop-clock pass of qb-vs-others), and since 3.3 the cadence is explicit, independent of what else the pass does (Huly QB-251). The park itself is race-free: `wait()` publishes a `_parked` flag, fences, re-checks the ring and waits on a predicate, while `notify()` fences after the enqueue and takes the mutex before it signals — the two fences forbid the enqueue-between-drain-and-wait window that the 3.0 form slept through (`src/qb/core/Main.h:557-567`, `src/qb/core/Main.h:666-700`). [The engine](../4_qb_core/engine.md) has the measured account.

Two scopes set latency:

| Call | Scope | Signature |
| --- | --- | --- |
| [`CoreInitializer::setLatency`](../4_qb_core/engine.md) | One core | `CoreInitializer &setLatency(qb::duration latency = qb::duration::zero()) noexcept` (`src/qb/core/Main.h:318`) |
| [`Main::setLatency`](../4_qb_core/engine.md) | Every registered core | `void setLatency(qb::duration latency = qb::duration::zero())` (`src/qb/core/Main.h:1107`) |
| [`CoreInitializer::setIdleSpin`](../4_qb_core/engine.md) | One core | `CoreInitializer &setIdleSpin(qb::duration idle_spin = kDefaultIdleSpin) noexcept` (`src/qb/core/Main.h:335`) |
| [`Main::setIdleSpin`](../4_qb_core/engine.md) | Every registered core | `void setIdleSpin(qb::duration idle_spin = CoreInitializer::kDefaultIdleSpin)` (`src/qb/core/Main.h:1116`) |

`Main::getLatency()` does not exist; read a single core's configured value with `engine.core(id).getLatency()`, which returns the `qb::duration` last set (`src/qb/core/Main.h:398`); `getIdleSpin()` is its twin (`src/qb/core/Main.h:403`).

### What is real multithreading, and what is not

This is the line the model draws:

- **Genuinely multi-threaded:** the inter-core mailbox layer. Multiple `VirtualCore` threads concurrently enqueue events into another core's MPSC mailbox; the lock-free ring buffer and the `condition_variable` wake-up are the only places where threads touch shared, concurrently-mutated memory. This surface is the framework's job, not yours.
- **Single-thread-per-core (no synchronization):** everything an actor sees. A `VirtualCore` owns its actors, its incarnation metadata and its actor registries exclusively on one thread and performs no synchronization on them (`src/qb/core/VirtualCore.h:407-411`, the `_ids`, `_actors` and `_service_actors` fields). Incarnation storage belongs to `detail::ActorIdPool` (`src/qb/core/detail/actor_id_pool.h:41-90`). The per-thread async I/O layer is the same: each thread has its own `thread_local` `listener::current` event loop, and I/O objects must never be shared across threads — safety comes from isolation, not locks (`src/qb/io/async/listener.h:259,288`). The coroutine scheduler is likewise mono-thread per `VirtualCore` (`src/qb/io/async/coroutine/scheduler.h:270-274`).

The practical rule: never touch another core's actor state directly, and never share an I/O object, coroutine, or `RefActorHandle` across threads. All cross-core communication goes through events into the destination core's mailbox.

## Configuring cores

All cores and their per-core settings must be configured *before* `Main::start()`. Calling `engine.core(id)` after the engine is running throws `std::runtime_error("Cannot access to CoreInitializers while engine is running")` (`src/qb/core/Main.cpp:967-969`). A core registered with zero actors fails engine startup, so only call `core(id)` for cores that will receive at least one actor (`src/qb/core/Main.cpp:707-709`).

The following pattern dedicates one zero-latency core to a hot accept loop and runs a pool of worker actors on other cores. It is an adapted, simplified version of the topology used by the auction-house example (whose real actors are `TcpListener` / `AuctionManager` and which also wires up a database); the snippet below distills just the core-placement and latency wiring.

```cpp
// src: examples/07-applications/02-auction-house/src/main.cpp (adapted/illustrative)
#include <qb/main.h>           // qb::Main, qb::CoreInitializer
#include <qb/io.h>             // qb::io::cerr
#include <qb/system/time.h>
// ... your actor headers: ListenerActor, WorkerActor ...

int main() {
    qb::Main engine;

    constexpr qb::CoreId kListenerCore = 0;
    constexpr qb::CoreId kFirstWorker  = 1;
    constexpr std::uint16_t kWorkers   = 3;

    // Worker pool: default latency (busy-spin) on cores 1..3, each pinned to
    // the matching physical CPU.
    std::vector<qb::ActorId> workers;
    for (qb::CoreId c = kFirstWorker; c < kFirstWorker + kWorkers; ++c) {
        engine.core(c).setAffinity(qb::CoreIdSet{c});
        auto id = engine.addActor<WorkerActor>(c);
        if (!id.is_valid()) {
            qb::io::cerr() << "failed to create worker on core " << c << "\n";
            return 1;
        }
        workers.push_back(id);
    }

    // Dedicated accept core: zero idle latency for minimal accept latency.
    engine.core(kListenerCore).setLatency(qb::duration::zero());
    auto listener = engine.addActor<ListenerActor>(kListenerCore, workers);
    if (!listener.is_valid())
        return 1;

    engine.start();   // spawn one qb::jthread per registered core, then run
    engine.join();    // block until every actor on every core has terminated
    return engine.hasError() ? 1 : 0;
}
```

To lower CPU on cores that tolerate a small wake-up delay, set a non-zero latency on those cores while keeping the hot core at zero. `Main::setLatency` overwrites the latency of *every* registered core, including any per-core settings. Add the actors first. Set the common latency next, then override individual cores.

```cpp
// src: examples/07-applications/01-taskmanager/src/main.cpp (adapted/illustrative latency topology)
#include <qb/main.h>             // qb::Main, qb::CoreInitializer
#include <qb/system/time.h> // qb::duration, qb::time_literals

using namespace qb::time_literals; // std::chrono suffixes (ms, us) re-exported into qb

// after the last addActor(): only the cores registered so far are set
engine.setLatency(1ms);                          // every registered core: park up to 1 ms
engine.core(0).setLatency(qb::duration::zero()); // hot loop, 100% CPU on core 0
engine.core(1).setLatency(200us);                // park up to 200 us when idle
```

`std::chrono::microseconds` (`200us`) and `std::chrono::milliseconds` (`1ms`) convert implicitly to `qb::duration`, which is `std::chrono::nanoseconds` (`src/qb/system/time.h:96`).

A per-core `setLatency` is idempotent — calling it more than once on the same core overwrites the previous value (`src/qb/core/Main.cpp:75-78`). `Main::setLatency` applies unconditionally to all registered cores (`src/qb/core/Main.cpp:822-825`), so a per-core override must follow it, not precede it. `setIdleSpin` follows both rules (`src/qb/core/Main.cpp:81-84`, `src/qb/core/Main.cpp:828-831`).

## Pitfalls

- **Affinity never fails loudly.** A refused pin — a CPU a cgroup took away after start, a Windows CPU in another processor group — only logs a warning (`src/qb/core/VirtualCore.cpp:723-724`), and a Windows GNU build pins nothing. Do not assume a thread is pinned because `setAffinity` returned; verify with `LOG_WARN` output or OS tooling if placement is load-bearing.
- **Logical core ids are not CPU numbers.** `engine.core(7)` registers logical core 7, pinned by default to the eighth CPU the process may run on — CPU 7 only on a host that restricts nothing — and to none when the process has fewer than eight. `setAffinity(qb::CoreIdSet{7})` asks for CPU 7 itself; `setAffinity(qb::CoreIdSet{qb::NoAffinity})` for no pin.
- **A core at latency 0 needs a CPU of its own.** It never parks, so more of them than the CPUs the process can run at once preempt one another and every event between two of them waits for a time slice. `start()` says so on stderr and in the log, counting the inherited mask and, on Linux, a cgroup v2 `cpu.max` quota (`src/qb/core/Main.cpp:621`, Huly QB-1082); give the cores that can wait a latency, or run fewer.
- **Configuration after `start()` throws.** Affinity, latency, and actor registration are start-time only. `engine.core(id)` after start throws `std::runtime_error` (`src/qb/core/Main.cpp:967-969`); read-only `usedCoreSet()` remains safe.
- **Empty cores abort startup.** Registering a core with no actors logs `VirtualCore(<id>).id(<thread>) Started with 0 Actor` and fails the start (`src/qb/core/Main.cpp:707-709`). Only configure cores you will populate.
- **`async = false` consumes the calling thread.** `start(false)` runs the last core's event loop on the caller (`src/qb/core/Main.cpp:900-912`) and normally blocks until that worker stops, so `start(false)` returning does not prove the other cores have stopped; call `join()` afterward when full shutdown matters. Use the default `start()` plus `join()` when the calling thread must keep doing other work. The caller's affinity, which its core pinned, is put back when `start(false)` returns, after a failed init as after a run (since 3.3, Huly QB-1083).
- **Non-zero latency caps responsiveness, not throughput.** A parked core wakes on `notify()` from a sender, but the worst case before a self-initiated wake is the configured `qb::duration`. Keep latency at zero on any core that drives time-critical I/O.
- **Never reach across a core boundary.** A `VirtualCore` owns its `_ids`, `_actors` and `_service_actors` on one thread (`src/qb/core/VirtualCore.h:407-411`). Incarnation storage is its `detail::ActorIdPool` (`src/qb/core/detail/actor_id_pool.h:41-90`); `listener::current` and the coroutine scheduler likewise remain thread-local (`src/qb/io/async/listener.h:259,288`, `src/qb/io/async/coroutine/scheduler.h:270-274`). Cross-thread access is undefined behavior; route everything through events into the destination mailbox.

## See also

- [Concurrency in qb](./concurrency.md) — the lock-free programming model that this runtime guarantees.
- [The actor model](./actor_model.md) — actors, ids, and lifecycle on a `VirtualCore`.
- [The event system](./event_system.md) — how events are addressed, pushed, and delivered.
- [The engine](../4_qb_core/engine.md) — `Main`, `VirtualCore`, and `CoreInitializer` reference.
- [Concurrency primitives](../0_foundations/concurrency_primitives.md) — the MPSC ring buffer and spinlock backing the mailboxes.
- [Core invariants](../7_reference/core_invariants.md) — thread-affinity, mailbox sizing, and shutdown rules in one place.
- [API overview](../7_reference/api_overview.md) — the `qb::duration` time vocabulary used by `setLatency`, and the `Main`/`VirtualCore`/`CoreInitializer` surface.
