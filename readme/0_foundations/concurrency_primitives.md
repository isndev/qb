# Concurrency primitives

> **Audience:** Contributor · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported) — 0cd84ee2

The lock-free building blocks under `qb/system/lockfree` — the SPSC ring buffer, the sharded MPSC ring built on it, an unbounded MPSC queue and a TTAS spinlock — plus the CPU facilities in `qb/system/cpu.h` they rest on, and the threading contract you must honour to use any of them directly.

**Prerequisites:** [Threading model](../2_core_concepts/threading_model.md), [Concurrency in qb](../2_core_concepts/concurrency.md) — **See also:** [Foundations overview](./README.md) · [Core invariants](../7_reference/core_invariants.md) · [The engine](../4_qb_core/engine.md) · [The pipe](./buffers.md)

## Summary

`qb` reaches for a lock only where it cannot avoid one. Every cross-core event travels through a lock-free multi-producer/single-consumer ring buffer, and there is no `std::mutex` anywhere on that path (`src/qb/core/Main.h:513`). This page documents the four primitives that make that possible — `qb::lockfree::spsc::ringbuffer`, the sharded `qb::lockfree::mpsc::ringbuffer` built on top of it (with its sibling `mpsc::block_ringbuffer`, the engine's mailbox), the unbounded `qb::lockfree::mpsc_unbounded_queue`, and `qb::lockfree::SpinLock` — and it is precise about which of them the engine actually uses, because two of the four it does not.

Application code rarely touches any of this. The actor model — `push`, `send`, `reply`, `broadcast` — is the supported interface for inter-actor and inter-core communication, and it abstracts every primitive below behind a safer, type-checked surface. Read this page when you are contributing to the engine, embedding a primitive in your own framework-adjacent code, or reasoning about why the message path has the performance and safety properties it does.

These primitives are correct only under tightly scoped threading contracts. Each one names exactly which thread may call which method. Violating that contract does not raise a compile error — it corrupts state silently. Treat the per-primitive contract sections below as load-bearing.

## The real-multithread contract

`qb-core` is a share-nothing runtime: each `VirtualCore` runs on one thread and never shares actor state, so almost nothing in the actor layer needs an atomic or a lock ([Core invariants](../7_reference/core_invariants.md)). The lock-free primitives are the narrow exception — they are the seam where genuinely concurrent threads meet. That seam is governed by one rule per primitive:

| Primitive | Concurrent producers | Concurrent consumers | Synchronization |
| --- | --- | --- | --- |
| `spsc::ringbuffer` | exactly one | exactly one | none (separate cache-line-isolated indices) |
| `mpsc::ringbuffer` / `block_ringbuffer`, indexed enqueue | one per index | exactly one | none — caller-bound producer slots |
| `mpsc::ringbuffer` / `block_ringbuffer`, round-robin enqueue | many | exactly one | per-producer `SpinLock` |
| `mpsc_unbounded_queue` | many | exactly one | lock-free (Michael-Scott) |

"Exactly one consumer" is not advisory. In the SPSC buffer, `write_index_` is written only from the enqueue side and `read_index_` only from the dequeue side; a second producer or a second consumer races those stores and the result is undefined (`src/qb/system/lockfree/spsc.h:363`). The MPSC `dequeue` and `consume_all` overloads are likewise single-consumer only (`src/qb/system/lockfree/mpsc.h:185-189`).

These types live in `qb` — the foundation shared by `qb-io` and `qb-core` — not in either library exclusively. They depend on [the time vocabulary](./time.md) (`qb::duration`, `qb::mono_time`) and on the cache-line constants from [`qb/utility/prefix.h`](./abi_and_build_fingerprint.md).

## `SpinLock`

- **Header:** `qb/system/lockfree/spinlock.h`
- **Type:** `qb::lockfree::SpinLock`

A test-and-test-and-set (TTAS) busy-wait mutex over a single `std::atomic<bool>` (`src/qb/system/lockfree/spinlock.h:205`). A contending thread loops ("spins") on a *relaxed load* — issuing `qb::spin_loop_pause()` between reads — and only retries the atomic exchange once the lock appears free (`src/qb/system/lockfree/spinlock.h:184-192`).

That shape is not a micro-optimisation. Retrying `exchange` back to back is a read-modify-write: it takes the cache line **exclusive** on every attempt, so N waiters ping-pong the line and actively starve the holder they are waiting on. Spinning on a relaxed load keeps the line shared. Measured over 20 000 acquisitions per thread, applying TTAS to the `trylock(int64_t)` wait loop — the one that previously had nothing between attempts at all — was 1.5× faster at 2 threads, ~1.8× at 4, and **4.3× at 8** with a longer critical section (`src/qb/system/lockfree/spinlock.h:107-114`).

`SpinLock` satisfies the C++ *BasicLockable* requirement (`lock()` / `unlock()`), so it composes directly with `std::lock_guard<SpinLock>` — which is exactly how `mpsc::ringbuffer` uses it (`src/qb/system/lockfree/mpsc.h:137`).

### Interface

```cpp
// src: src/qb/system/lockfree/spinlock.h
namespace qb::lockfree {
class SpinLock {
public:
    SpinLock() noexcept;                                       // starts unlocked
    SpinLock(const SpinLock &) = delete;                       // non-copyable
    SpinLock(SpinLock &&)      = delete;                       // non-movable

    [[nodiscard]] bool locked() const noexcept;                // is the lock held?
    [[nodiscard]] bool trylock() noexcept;                     // one attempt, no spin
    [[nodiscard]] bool trylock(int64_t spin) noexcept;         // up to `spin` retries
    [[nodiscard]] bool trylock_for(qb::duration timespan) noexcept;
    [[nodiscard]] bool trylock_until(qb::mono_time deadline) noexcept;
    void lock() noexcept;                                      // spin until acquired
    void unlock() noexcept;
};
}
```

### Contract and behavior

- **Non-copyable, non-movable.** All four copy/move special members are deleted (`src/qb/system/lockfree/spinlock.h:53,58,68,73`). A `SpinLock` must stay put in memory — embed it as a member, never pass it by value.
- **Timed methods use the monotonic clock.** `trylock_for(qb::duration)` computes its deadline with `qb::mono_now()` (steady clock), never wall time, so adjusting the system clock cannot extend or shorten the wait (`src/qb/system/lockfree/spinlock.h:135-138`). `trylock_until(qb::mono_time)` delegates to `trylock_for(deadline - qb::mono_now())` (`src/qb/system/lockfree/spinlock.h:171-174`). This is [the two-instant-types rule](./time.md#mono_time-and-wall_time-do-not-mix) paying for itself in the framework's own code.
- **A past deadline degrades to a single try.** Because `trylock_until` subtracts the current time from the deadline, a deadline already in the past yields a negative `qb::duration`; the `do … while` body still runs once, so the call performs exactly one non-blocking `trylock()` and returns its result rather than failing outright (`src/qb/system/lockfree/spinlock.h:141-147`).
- **Each load-spin iteration consumes one unit of the caller's budget** in `trylock(int64_t)`, so total work stays bounded by `spin`, and a free lock is still acquired on the first attempt (`src/qb/system/lockfree/spinlock.h:116-120`).
- **Try-acquire results are `[[nodiscard]]`.** `trylock`, its timed variants, and `locked()` are all marked; ignoring the return value is a logic error the compiler will warn about.

### When to reach for it

Use `SpinLock` only for critical sections that are a handful of instructions long and contended rarely, where the syscall overhead of a `std::mutex` would dominate. The cost model is the inverse of a sleeping mutex: a thread that cannot acquire the lock burns 100% of its core spinning. If the section can be held for more than a few instructions, or contention is high, a `std::mutex` is the correct choice.

**Inside the framework it is used in exactly one place** — the MPSC round-robin enqueue overloads — and the engine does not call those. See the MPSC section below.

## SPSC ring buffer

- **Header:** `qb/system/lockfree/spsc.h`
- **Types:** `qb::lockfree::spsc::ringbuffer<T, _MaxSize>` (fixed) and `qb::lockfree::spsc::ringbuffer<T, 0>` (runtime-sized)

A bounded, wait-free single-producer/single-consumer FIFO. The producer advances `write_index_`; the consumer advances `read_index_`. Each side owns two cache lines, each in its own two-line block (a line and its spatial-prefetch partner): a *private* line holding its working index and a snapshot of the *other* side's index (`write_index_local_` + `cached_read_index_` for the producer, `read_index_local_` + `cached_write_index_` for the consumer), and a *published* line holding nothing but the index the peer reads (`src/qb/system/lockfree/spsc.h:109-128`). The fast path proves "not full" / "not empty" from its private line alone and re-reads the peer's published line only when the snapshot says otherwise; and a side only ever *writes* the line it publishes on — the working copy is what it reads. That last rule is measured, not stylistic: until 3.2 `write_index_` shared its line with the producer's snapshot, so every `enqueue` re-read the line the consumer was polling, a cross-core miss on every hop once the poll had snooped it away; keeping the working index private took qb's two-core ping-pong from 212 to 165 ns per round trip and the 100-actor cross-core ring from 115 to 80 ns per hop, same-core figures unchanged. Coordination uses acquire/release ordering on the published indices; no lock is taken on either side.

### Type requirements and capacity

- **`T` must be trivially copyable.** A `static_assert` enforces this, because the bulk enqueue/dequeue paths move elements with `std::memcpy` (`src/qb/system/lockfree/spsc.h:104-105`). The single-element `enqueue(T const&)` placement-news a copy, but for the trivially-copyable `T` the type allows, that is byte-equivalent to the bulk `memcpy`; no per-element constructor or destructor runs on the bulk path.
- **One slot is reserved.** A buffer of requested capacity *N* allocates *N + 1* slots: the extra slot disambiguates full from empty (the buffer is full when advancing the write index would collide with the read index). Usable capacity equals the requested `_MaxSize` (fixed variant) or the constructor argument (runtime variant) (`src/qb/system/lockfree/spsc.h:696`).
- **Fixed vs. runtime size.** `ringbuffer<T, _MaxSize>` embeds a `std::array<T, _MaxSize + 1>` sized at compile time. `ringbuffer<T, 0>` takes the size as a constructor argument and allocates `new T[size + 1]` (`src/qb/system/lockfree/spsc.h:823-825`).

### Interface

The two specializations expose the same public surface (signatures shown for the fixed variant):

```cpp
// src: src/qb/system/lockfree/spsc.h
namespace qb::lockfree::spsc {
template <typename T, std::size_t _MaxSize>
class ringbuffer {
public:
    // --- producer side (one thread only) ---
    bool   enqueue(T const &t) noexcept;                       // one item; false if full
    template <std::same_as<bool> auto _All = true>
    size_t enqueue(T const *t, size_t size) noexcept;          // bulk; returns count enqueued

    // --- consumer side (one thread only) ---
    bool   dequeue(T *ret) noexcept;                           // one item; false if empty
    size_t dequeue(T *ret, size_t size) noexcept;              // bulk; returns count dequeued
    template <typename Func>
    size_t dequeue(Func const &func, T *ret, size_t size);            // conditionally noexcept; callback exceptions propagate
    template <typename Func>
    size_t consume_all(Func const &func) noexcept;             // func(segment, len) per segment

    // --- consumer side only: reads the consumer's private read index ---
    [[nodiscard]] bool empty() const noexcept;
};
}
```

- **Bulk enqueue is all-or-nothing by default.** The `_All` template parameter defaults to `true`: `enqueue<true>(t, size)` enqueues every element or none, returning `0` when there is insufficient room (`src/qb/system/lockfree/spsc.h:501-503`). Set `_All = false` for a partial enqueue that takes as many elements as fit. `_All` is a `bool`, never an integer — it is `std::same_as<bool> auto` in every bulk overload of both rings since 3.3, so `enqueue<0>(t, size)` does not compile (Huly QB-980).
- **The fixed-size ring also exposes `enqueue_with(count, fill)`.** With room for `count` items it invokes `fill(first, first_count, second, second_count)` once over the two writable runs, then publishes with one release store. It returns `count`, or zero without invoking the callback when the request is empty or cannot fit. The callback must be `noexcept`, initialize every requested item, and neither re-enter this producer nor retain the spans. The consumer cannot see the new range until publication (`src/qb/system/lockfree/spsc.h:415-440`, `:749-753`). The engine's internal closable ring exposes the same transaction and uses it for direct replies, including multi-bucket events split across wrap (`src/qb/system/lockfree/spsc.h:967-971`). This two-argument convenience overload is not supplied by the runtime-sized specialization.
- **`consume_all` avoids the intermediate copy** — and that is exactly why it is the dangerous overload. It invokes `func` directly over the buffer's internal storage, passing a `T *` to the start of one contiguous segment and that segment's element count. Because the ring wraps, a full traversal can call the `functor` **twice**, once per segment (`src/qb/system/lockfree/spsc.h:611-612`).

> **`consume_all` is only safe when one ring slot is one independent item.** The producer's bulk `enqueue` deliberately writes across the wrap with a two-section `memcpy`, so a logical item spanning several slots — a multi-bucket `qb::Event` is the obvious one — is split by that second call. A consumer that parses variable-length items by an embedded size field then reads a header whose item runs past the end of the segment. When items can span more than one slot, use the copy-out `dequeue(func, scratch, n)` overload instead: it reassembles the batch contiguously before calling the functor. This is not a hypothetical distinction — it is why the engine drains its mailbox through the copy-out overload (`mpsc::consume_all(func, scratch, chunk)`, which forwards to this one) rather than the in-place `consume_all(func)` (`src/qb/system/lockfree/spsc.h:583-591`).

### Where the engine uses it

The SPSC buffer is the building block of the MPSC mailbox, not a directly used type in the actor layer. Each producer slot of the inter-core mailbox is one SPSC ring buffer (next section).

## MPSC ring buffer

- **Header:** `qb/system/lockfree/mpsc.h`
- **Types:** `qb::lockfree::mpsc::ringbuffer<T, max_size, nb_producer>` (fixed producer count), `qb::lockfree::mpsc::ringbuffer<T, max_size, 0>` (runtime producer count) and `qb::lockfree::mpsc::block_ringbuffer<T, max_size>` (runtime producer count, every ring built by the constructor — the engine's mailbox, since 3.3)

A bounded multi-producer/single-consumer ring buffer of per-producer SPSC rings: an array of them, built with the object, in the fixed-producer form; one slot per producer in the runtime form, whose ring is constructed by that producer's first enqueue (below); one block of them in `block_ringbuffer`, every ring built by its constructor (below). Each producer owns a dedicated SPSC ring, so producers that write to distinct rings never contend; the single consumer drains across all rings. Each `Producer` struct pads its `SpinLock` out to a full cache line to keep producers off each other's cache lines (`src/qb/system/lockfree/mpsc.h:61`).

This is the core data structure for inter-`VirtualCore` communication. Each destination core owns one mailbox; every other core writes into its own dedicated SPSC slot of that mailbox, and the destination core is the sole consumer that drains across all slots:

```mermaid
flowchart LR
    P0["VirtualCore 0<br/>(producer)"]
    P1["VirtualCore 1<br/>(producer)"]
    PN["VirtualCore N<br/>(producer)"]
    subgraph MB["Destination Mailbox — mpsc::block_ringbuffer&lt;EventBucket, MaxRingEvents&gt;"]
        direction TB
        R0["Producer slot 0<br/>SPSC ring"]
        R1["Producer slot 1<br/>SPSC ring"]
        RN["Producer slot N<br/>SPSC ring"]
    end
    DC["Destination VirtualCore<br/>(single consumer)"]
    P0 -- "enqueue(0, bucket)" --> R0
    P1 -- "enqueue(1, bucket)" --> R1
    PN -- "enqueue(N, bucket)" --> RN
    R0 -- "consume_all(func, scratch, chunk) drains each ring" --> DC
    R1 --> DC
    RN --> DC
```

The producer index is the **sender's** resolved core id, so each producer is permanently bound to one slot and rides the lock-free indexed path — no `SpinLock`, no cross-producer contention (see `SharedCoreCommunication::send`, below). The single consumer's `dequeue` advances `ret` by the count taken from each ring, so slots append rather than overwrite (`src/qb/system/lockfree/mpsc.h:185-189`).

### Two enqueue families — read this before using

The enqueue API splits into two families with very different safety properties. Choosing the wrong one is the most common way to misuse this type.

**Indexed enqueue — no lock, caller-bound producers.** The compile-time `enqueue_at<_Index>(...)` and runtime `enqueue(index, ...)` overloads take **no lock**. They write straight into the SPSC ring at that index, which is correct only if at most one thread ever uses a given index (`src/qb/system/lockfree/mpsc.h:76-79`, `:104-107`). The compile-time form was spelled `enqueue<_Index>` until 3.3 and was renamed with no alias, because an explicit `enqueue<false>(t, n)` was ambiguous with it — `false` converts to an index (Huly QB-980). This is the fast path: when each producer thread is permanently bound to its own ring — as in the engine, where the producer index is the sender core's id — no synchronization is needed at all.

**Round-robin enqueue — `SpinLock`-guarded, any thread.** The `enqueue(T const&)` and `enqueue(T const*, size)` overloads pick a producer ring via a `static thread_local` counter modulo the producer count, then take that producer's `SpinLock` under a `std::lock_guard` before writing (`src/qb/system/lockfree/mpsc.h:135-138`). These overloads are safe to call concurrently from arbitrarily many threads, at the cost of the spinlock; the modulo also balances load across rings. That counter is one per overload instance — the single-item form, `enqueue<true>(t, size)` and `enqueue<false>(t, size)` each rotate on their own — and every ring of the same type shares it on a given thread; a thread's items stay in order within a producer ring, not across rings. Like every other bulk overload, the round-robin one accepts an explicit `_All`: `enqueue<false>(t, size)` enqueues as many items as fit (callable since 3.3). That `_All` is a `bool`, never an integer — `std::same_as<bool> auto` — so the old index spelling `enqueue<0>(t, size)` does not compile rather than landing here.

> **Where the framework's only `SpinLock` lives, precisely.** All six `std::lock_guard<SpinLock>` sites in the tree are inside these round-robin overloads — `src/qb/system/lockfree/mpsc.h:137` and `:157` in the fixed-producer specialisation, `:646` and `:666` in the runtime one, `:1000` and `:1016` in `block_ringbuffer`. **The engine calls none of them.** `SharedCoreCommunication::send` and `send_reply` select their own resolved producer index, either through the indexed bulk overload or `ringOf(source_index).enqueue_with` (`src/qb/core/Main.cpp:297-307`, `:330-339`, `:367-383`, `:404-421`), so an enqueue takes no lock. The mailbox's own mutex is outside the ring: `Mailbox::notify()` takes it after the enqueue, and only when the destination core has announced a park (`src/qb/core/Main.h:666-700`).

```cpp
// src: src/qb/system/lockfree/mpsc.h
namespace qb::lockfree::mpsc {
template <typename T, std::size_t max_size, size_t nb_producer = 0>
class ringbuffer {
public:
    // --- indexed enqueue: NO lock; one thread per index ---
    template <size_t _Index>             bool   enqueue_at(T const &t);
    template <size_t _Index, std::same_as<bool> auto _All = true>
                                         size_t enqueue_at(T const *t, size_t size);
    bool   enqueue(size_t index, T const &t);
    template <std::same_as<bool> auto _All = true>
    size_t enqueue(size_t index, T const *t, size_t size);

    // --- round-robin enqueue: per-producer SpinLock; any thread ---
    size_t enqueue(T const &t);
    template <std::same_as<bool> auto _All = true>
    size_t enqueue(T const *t, size_t size);

    // --- consumer side (one thread only) ---
    size_t dequeue(T *ret, size_t size);                       // TOTAL budget across all rings
    template <typename Func>
    size_t consume_all(Func const &func, T *scratch, size_t chunk); // chunk is PER-PRODUCER
    template <typename Func>
    size_t consume_all(Func const &func);                      // in-place, no copy

    auto  &ringOf(size_t index);                               // direct SPSC-ring access (producer side)

    // --- runtime form only (nb_producer == 0) ---
    size_t rings() const noexcept;                             // producer rings constructed so far
};

// The engine's mailbox: the runtime form's members, every ring built by the constructor in one block; its rings
// built closed when Closed is (Windows: always).
template <typename T, std::size_t max_size, bool Closed = /* true on Windows */>
class block_ringbuffer {
public:
    explicit block_ringbuffer(std::size_t nb_producer);
    // enqueue_at, enqueue (indexed and round-robin), dequeue, has_data, both consume_all, ringOf:
    // as ringbuffer<T, max_size, 0> above
    size_t      rings() const noexcept;                        // nb_producer: every ring, from construction
    static constexpr bool closed() noexcept;                   // Closed: rings built closed
    void const *block() const noexcept;                        // where the rings are
    size_t      block_bytes() const noexcept;
};
}
```

### Contract and behavior

- **At least one producer is required (runtime variants).** `ringbuffer<T, max_size, 0>` deletes its default constructor and asserts `nb_producer > 0` in its constructor, because the round-robin paths compute `tl_index % _nb_producer` — zero producers would be a division by zero (`src/qb/system/lockfree/mpsc.h:552-562`); `block_ringbuffer` asserts it before it takes its block (`src/qb/system/lockfree/mpsc.h:895-898`).
- **A producer's ring exists once it has enqueued (runtime variant, since 3.3).** Construction allocates one slot per producer — eight to a 64-byte cache line, in whole lines (`src/qb/system/lockfree/mpsc.h:364-370`) — and constructs no ring. The first enqueue on an index, by any of the producing forms, constructs that producer's ring and publishes it: the slot is claimed by a compare-exchange, so two threads never construct one ring, and published by a release store; every reader loads a slot with acquire, so the ring's indices are constructed before anyone else uses them, and a claimed slot reads as empty (`src/qb/system/lockfree/mpsc.h:502-524`). The construction is default-initialisation: the ring's lock and index lines are written, its slot array is not, so the pages of a ring become the process's only as its producer writes them. Where a ring lives is the platform's. On POSIX it is built in its place in one block the constructor takes for all of them from `qb::allocator::region_allocator` — from 64 KiB a `region_cache` region of whole pages, whose pages no ring was written into are not the process's — and whose last bytes hold the slots, so the buffer holds nothing on the heap but its own object. On Windows it is a region of its own, allocated by that first enqueue, since a committed mapping would commit every page of a block. Either way the regions stay mapped for the next buffer of their size when this one is destroyed, so it builds its rings in pages already faulted. A region is page-aligned, so each ring starts at its own offset (`stagger_of`) in the bytes the page rounding leaves — five 128-byte slots further for each producer of a buffer and one for each step of the buffer's colour, the next value of a counter — 28 slots for engine-sized rings, the stride the block's 66 176-byte rings keep by themselves — where rings at the start of their regions would put every ring's index lines in one L1 set and one 4K-aliasing class, the hazard `segmented_pipe` staggers its segments against (`src/qb/system/lockfree/mpsc.h:441-443`). The consumer's walks — `has_data`, both `consume_all`, `dequeue` — skip a slot that holds no ring: one load, where an unused ring used to cost the two lines of its header. The price, on Windows, is on the first enqueue only: it allocates, so it can throw `std::bad_alloc`; on POSIX only the constructor can. Until 3.3 the runtime form value-initialised a `std::vector` of all its rings at construction, every byte written — what made an engine's mailboxes `N²` written rings before its first event (Huly QB-203). `rings()` counts the rings constructed so far, from any thread (`src/qb/system/lockfree/mpsc.h:807-813`). The engine's mailbox is not this form: a consumer whose walks skip empty slots returns to its live rings sooner and polls their published indices harder, and a chain of eight cores passing one event ran 9 % slower for it — the mailbox is `block_ringbuffer` (next).
- **`block_ringbuffer` builds every ring at construction, and on Windows commits a ring's slots on its first write (since 3.3).** Its block holds `nb_producer` rings at the stride the vector of rings had, each constructed by default-initialisation — its lock and index lines written, a page per ring (two for the one ring in eight whose 640-byte header straddles a page, with the engine's buckets), its slot array left to its producer's writes — and every member reads a ring where the block holds it, as the vector did: no slot loaded, no test (`src/qb/system/lockfree/mpsc.h:910-928`). On POSIX the block is a `region_cache` region. On Windows, where a committed mapping commits every page whether written or not, it is a RESERVED region: the constructor commits each ring's header pages and builds the ring CLOSED — full to its producer, empty to its consumer, a mark (`~max_size`, a sign bit no index has) in the consumer's published line (`src/qb/system/lockfree/spsc.h:274-277`). The producer's first write — any producing form, or `write_room` through `ringOf` — finds no room on its snapshot, reloads the consumer's published index as every refused snapshot does, finds the ring closed, commits its slots and opens it (`src/qb/system/lockfree/spsc.h:302-311`, `:290-296`). A write that fits tests nothing new; a refused commit terminates, the send path being `noexcept`. Only a closed block's rings carry that test (`spsc::internal::closable_ringbuffer`, the `Closed` template parameter, true on Windows by default): an open block's are `spsc::ringbuffer`, and a POSIX engine compiles none of the protocol. A ring has one producer by construction — one thread per index, and the engine passes each sender core's own — so two threads never race its first write; the round-robin forms open a ring under its producer's lock. Built closed on POSIX too (`block_ringbuffer<T, N, true>`), the rings commit nothing there and run the protocol where ThreadSanitizer sees it. At rest, 64 producers in each of 64 buffers — an engine of 64 cores — hold 18 MiB of ring headers (resident on POSIX, committed on Windows), and on Windows 271 MB of address space reserved; the blocks go back to the region cache with the buffers, what was committed in them kept, for the next of their size.
- **`dequeue(T*, size)` appends across producers.** The single-consumer drain advances the output pointer by the count taken from each ring, so items from later producers are appended after earlier ones rather than overwriting them. The in-source comment is explicit that the alternative is silent data loss (`src/qb/system/lockfree/mpsc.h:185-189`).
- **`ringOf(index)` is an escape hatch.** It returns the underlying SPSC ring by reference for direct access — in the runtime form, constructing it first if its producer has not enqueued yet, exactly as that first enqueue would; in `block_ringbuffer`, closed if it was built closed, its first write through the handle opening it. It is a producer-side handle: the SPSC single-producer/single-consumer contract then applies to whatever you do with it; there is no MPSC-level guard.

### Where the engine uses it

Each `VirtualCore` consumes from exactly one inbound mailbox. A `Mailbox` is a `lockfree::mpsc::block_ringbuffer<EventBucket, MaxRingEvents>` (`src/qb/core/Main.h:513`) with the producer count fixed at construction to the number of cores (`src/qb/core/Main.cpp:174-177`). The mailboxes are owned by an internal `SharedCoreCommunication` instance held by `qb::Main` (`src/qb/core/Main.h:444`). Its constructor builds every ring, in `Main::start()`, each a page of lock and index lines in the mailbox's block with its slot array untouched, and its producers and consumer read a ring where the block holds it, as 3.2's vector of rings had them (`src/qb/system/lockfree/mpsc.h:910-928`). On Windows the block is reserved and each ring closed until the first event its producer core sends, which commits the ring's slots (above). An engine's mailboxes hold the pages its cross-core traffic has written — at most `N × (N − 1)` rings' worth on a full mesh — plus a page per pair of cores, where they were `N²` rings, every byte written at `Main::start()`, until 3.3. The memory arithmetic is on [the pipe](./buffers.md#memory-it-grows-and-it-does-not-come-back).

- **`EventBucket`** is a cache-line-aligned padding unit (`QB_LOCKFREE_EVENT_BUCKET_BYTES`, equal to `QB_LOCKFREE_CACHELINE_BYTES`, default 64) so event payloads stay cache-aligned in the ring (`src/qb/utility/prefix.h:68,138-139`).
- **`MaxRingEvents`** is `uint16_t::max() / QB_LOCKFREE_EVENT_BUCKET_BYTES` — **1023** at the default cache line — the per-producer ring capacity, derived so a bucket count fits a 16-bit field (`src/qb/core/Main.h:447`). It is also the widest event that can *ever* cross a core boundary: `VirtualCore::kMaxDeliverableBuckets` is defined as this same constant (`src/qb/core/VirtualCore.h:178`), and a wider event is disposed rather than retried, because the ring enqueue is all-or-nothing and no amount of draining would help.
- **Producers are core-bound.** `SharedCoreCommunication::send` enqueues into the destination mailbox with the *sender's* resolved core id as the producer index — `_mail_boxes[dest_index]->enqueue(source_index, …)` (`src/qb/core/Main.cpp:337`) — so the engine rides the lock-free runtime-indexed path, not the spinlock-guarded round-robin path.
- **The single consumer drains via the copying `consume_all` overload.** `VirtualCore::__receive__` calls `_mail_box.consume_all(func, _event_buffer->data(), MaxRingEvents)`, which copies each producer ring's pending `EventBucket`s into the core's event buffer and then invokes the functor over that buffer (`src/qb/core/VirtualCore.cpp:474-483`). It is **not** the in-place `consume_all(func)` overload, and it cannot be: an event spans several buckets, so the wrap-splitting warning above applies directly. The third argument is a **per-producer** batch limit, not a total budget — that is what makes one call drain every peer core's ring rather than stopping at the first saturated one. It was spelled `dequeue(func, ret, size)` before 3.0, a name that read as a bounded sibling of `dequeue(T*, size)` and was not one.
- **Idle parking is a `condition_variable` or the core's own io loop, never the ring.** A `Mailbox` wraps the ring with a `std::mutex`/`std::condition_variable` pair used only when a core parks at non-zero latency: the consumer announces the park in a cache-line-aligned `_parked` flag (`Park::Cv` on the condition variable; `Park::Loop` when the core owns io watchers and blocks inside its io loop through `wait(listener &)` instead), both sides issue a `seq_cst` fence (a Dekker pair), and a busy producer calls `notify()` to wake an idle consumer — taking the mutex only when a park was announced, re-reading which park under it, and ending a loop park with `listener::wake()` (libev's `ev_async_send`) rather than the condition variable, so the wake-up cannot be lost on either shape (`src/qb/core/Main.h:523-526`, `:557-567`, `:608-623`, `:666-700`; the producer side is `src/qb/core/VirtualCore.cpp:2392`). At zero latency the consumer spins, `wait()` returns at once and `notify()` is only its fence — issued on purpose, because the same `seq_cst` fence drains the producer's store buffer and makes the event just enqueued visible now (measured: without it the spinning two-core ping-pong was *slower* than the parking one). This parking lock is off the message path — the ring itself stays lock-free.

The full back-pressure protocol when a peer mailbox is full (bounded spin-then-yield, partial flush, guaranteed termination) is documented in [Core invariants](../7_reference/core_invariants.md#bounded-inter-core-flush-no-cross-core-deadlock).

## Unbounded MPSC queue

- **Header:** `qb/system/lockfree/mpsc_unbounded_queue.h`
- **Type:** `qb::lockfree::mpsc_unbounded_queue<T>`

A lock-free, unbounded multi-producer/single-consumer queue implementing the Michael-Scott linked-list algorithm. Unlike the bounded `mpsc::ringbuffer`, it never reports "full" — it allocates a heap node per pushed item. The header names its intended use cases as coroutine ready-queues, task queues, and work-stealing tails, where back-pressure is handled elsewhere (`src/qb/system/lockfree/mpsc_unbounded_queue.h:7`).

**It is a standalone primitive offered to you: the engine's inter-core message path uses the bounded `mpsc::ringbuffer`, not this queue.** Nothing under `qb/src` instantiates it; its only user in this checkout is its own unit test, `qb/tests/core/unit/lockfree/mpsc-unbounded-queue.cpp`. That is a deliberate statement, not an omission — reading it as engine machinery would give you the wrong answer to "how much does qb allocate per message?", which in steady state is nothing at all.

```cpp
// src: src/qb/system/lockfree/mpsc_unbounded_queue.h
namespace qb::lockfree {
template <typename T>
class mpsc_unbounded_queue : public nocopy {
public:
    void push(T item);                       // lock-free; safe from many producers
    bool pop(T &out);                        // single consumer only; false if empty
    [[nodiscard]] std::size_t size() const;  // approximate
    [[nodiscard]] bool empty() const;        // approximate; consumer only
};
}
```

### Contract and behavior

- **`push()` is lock-free and multi-producer-safe.** Any number of threads may push concurrently. A push allocates one heap node and links it via an atomic `exchange` on the tail (`src/qb/system/lockfree/mpsc_unbounded_queue.h:80-84`).
- **`pop()` is single-consumer only.** Only the one designated consumer thread may call `pop()`; it moves the value into `out` and returns `false` when the queue is empty, and a move-assignment that throws leaves the queue exactly as it was — the item still at its head and counted (`src/qb/system/lockfree/mpsc_unbounded_queue.h:107-127`; 3.3, Huly QB-281).
- **`T` must be movable.** `push` takes `T` by value and moves it into the node; `pop` moves the node's value into `out` (`src/qb/system/lockfree/mpsc_unbounded_queue.h:43`).
- **`size()` and `empty()` are approximate, and the direction of the error is fixed.** The producer increments the counter *before* publishing the node, so `size()` can only ever over-estimate — an item is counted a few instructions before it becomes poppable (`src/qb/system/lockfree/mpsc_unbounded_queue.h:98-99`). Ordering it the other way round leaves a one-instruction window in which the consumer's `fetch_sub` runs against a counter that was never incremented, and on an unsigned counter at zero that wraps to `SIZE_MAX`. Only the consumer should consult either, and only as a hint (`src/qb/system/lockfree/mpsc_unbounded_queue.h:130-143`).
- **A sentinel node always remains.** The constructor allocates one sentinel and points both `head_` and `tail_` at it; the destructor walks from `head_` deleting every remaining node (`src/qb/system/lockfree/mpsc_unbounded_queue.h:64-68`, `:70-77`). Each `push` adds a heap node; each `pop` frees the consumed one. This trades the ring buffer's zero-allocation steady state for unbounded capacity.

## The CPU layer underneath

`qb/system/cpu.h` supplies the two things the primitives above need from the hardware, plus a host-query class.

**`qb::spin_loop_pause()`** is the pause hint every wait loop on this page issues between reads: `_mm_pause` on x86, `yield` on AArch64 and 32-bit ARM, `__dmb` under MSVC on ARM64, and `std::this_thread::yield()` as a portable last resort (`src/qb/system/cpu.h:319-326` for x86, `:337-350` for ARM). It is `inline` and `noexcept` everywhere.

**`qb::CPU`** is a static-only, non-instantiable class of host queries — every special member is deleted (`src/qb/system/cpu.h:116-122`):

| Member | Returns |
|---|---|
| `Architecture()` | the CPU brand string |
| `Affinity()` | the number of logical processors available |
| `LogicalCores()` / `PhysicalCores()` / `TotalCores()` | core counts; `TotalCores()` is the `{logical, physical}` pair, and either is `-1` when unknown. Physical cores come from the OS topology — `GetLogicalProcessorInformation` on Windows, `hw.physicalcpu` on macOS, the distinct core sibling sets of the online CPUs in sysfs on Linux — and are `-1` on any other POSIX rather than a guess (before 3.3 Linux reported the logical count twice) |
| `ClockSpeed()` | clock in Hz, or `-1` when unavailable |
| `HyperThreading()` | whether logical differs from physical; `false` when either count is unknown |
| `ThreadPinningSupported()` | whether OS-level thread pinning actually takes effect on this host |

The last one deserves its own paragraph, because it exists to make a silent no-op observable. `qb::CoreInitializer::setAffinity()` is best-effort by design: a failed pin only warns and never fails `VirtualCore` init. On **Apple Silicon** it does not merely fail — macOS has no `pthread_setaffinity_np`, qb emulates one with `thread_policy_set(THREAD_AFFINITY_POLICY)`, and arm64 macOS does not implement that flavor: every call answers `KERN_NOT_SUPPORTED` (measured: Apple M4 Pro, Darwin 25.6.0, `ret == 46` for every core), and qb's shim deliberately reports *success* for that code so it does not warn on every core of every run. Pinning therefore does nothing there, silently. `ThreadPinningSupported()` is what lets a test or a user branch on that instead of assuming (`src/qb/system/cpu.h:167-197`).

It is determined once per process and cached, by a **runtime probe** on macOS rather than an `#ifdef __aarch64__` — because an x86_64 binary under Rosetta 2 runs on an arm64 kernel, so only a runtime probe gives the right answer. On other POSIX and on Windows it is `true`, meaning the *mechanism* exists; an out-of-range `CoreId` or a restrictive cgroup can still make an individual request fail. And `true` on macOS is a weaker guarantee than `true` on Linux or Windows even where the flavor is implemented: `<mach/thread_policy.h>` describes it as experimental and as a scheduler *hint* that groups threads sharing an affinity tag onto a shared L2, not a pin to CPU N.

Two RAII helpers also live in this header, for no reason other than that this is where they are declared: `qb::resource(handle, deleter)` wraps a raw handle in a `std::unique_ptr` with a custom deleter (`src/qb/system/cpu.h:49-53`), and `qb::scope_guard(callable)` runs a callable on scope exit unless `dismiss()`ed (`src/qb/system/cpu.h:77-83`). `scope_guard` is `[[nodiscard]]`, move-constructible (the moved-from guard dismisses itself) and neither copyable nor move-assignable.

## Pitfalls

- **Adding a second producer or consumer to an SPSC ring is undefined behavior, not a slowdown.** The indices are not CAS-protected; they assume one writer each. If you need many producers, use `mpsc::ringbuffer` (bounded) or `mpsc_unbounded_queue` (unbounded).
- **`consume_all` splits an item that spans the wrap.** Use the copy-out `dequeue(func, scratch, n)` overload whenever one logical item can occupy more than one slot (`src/qb/system/lockfree/spsc.h:583-591`).
- **The MPSC indexed enqueue overloads take no lock.** `enqueue_at<_Index>` and `enqueue(index, …)` are safe only when one thread owns that index. If multiple unbound threads must push, use the round-robin `enqueue(T const&)` overloads, which take the per-producer `SpinLock`. The runtime-index and round-robin overloads still share the name `enqueue` — a leading index argument is what selects the lock-free one; confirm which one you are calling.
- **A non-trivially-copyable `T` will not compile in an SPSC/MPSC ring.** The `static_assert` is deliberate: the bulk paths `memcpy` (`src/qb/system/lockfree/spsc.h:104-105`). Store handles, pointers, or trivially-copyable structs; for arbitrary movable types use `mpsc_unbounded_queue`.
- **A spinlock under real contention wastes a core.** `SpinLock::lock()` never sleeps. Use it only for sections of a few instructions with rare contention; otherwise prefer `std::mutex`.
- **`mpsc_unbounded_queue::size()` over-estimates and can change between the call and the next line.** It is a hint for the consumer, never a loop bound (`src/qb/system/lockfree/mpsc_unbounded_queue.h:130-143`).
- **`mpsc_unbounded_queue` allocates on every push.** It is unbounded by design; if you need a fixed memory ceiling or zero steady-state allocation, the bounded `mpsc::ringbuffer` is the right tool.
- **`setAffinity` can be a silent no-op.** Ask `qb::CPU::ThreadPinningSupported()` before attributing a performance result to pinning (`src/qb/system/cpu.h:167-197`).
- **Do not reach for these in application code.** For inter-actor and inter-core messaging, use `push`, `send`, `reply`, and `broadcast` ([The event system](../2_core_concepts/event_system.md)). They enforce the threading contract for you and are the supported, type-checked path.

## See also

- [Foundations overview](./README.md) — the rest of the layer below the event loop.
- [The pipe](./buffers.md) — the single-threaded buffer that feeds these rings, and where the memory arithmetic for a mailbox lives.
- [The time vocabulary](./time.md) — `qb::duration` and `qb::mono_time`, which `SpinLock`'s timed methods take.
- [Threading model](../2_core_concepts/threading_model.md) — how a `VirtualCore` maps to a thread and how cross-core events ride the MPSC mailbox.
- [Core invariants](../7_reference/core_invariants.md) — the share-nothing contract and the mailbox back-pressure protocol.
- [The engine](../4_qb_core/engine.md) — `qb::Main`, `SharedCoreCommunication`, and core lifecycle.
- [API overview](../7_reference/api_overview.md) · [Glossary](../7_reference/glossary.md) — SPSC, MPSC, mailbox, and false-sharing definitions.
