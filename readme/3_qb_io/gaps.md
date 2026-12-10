# What has no coroutine form, and why

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported) — 90fa721f

`qb-io` has a full coroutine layer, and most of it is not connected to the network stack. Four capabilities have **no** `co_await` spelling — accept, QUIC, signals, and file I/O — and three more are synchronous in a way a coroutine cannot hide: hostname resolution, key derivation, and compression. This page names each one, gives the structural reason, and says what to do instead. Read it before you go looking for an awaiter that is not there.

What changed in 3.3 is the remedy for the blocking ones. A blocking file read, a `getaddrinfo`, a KDF and a compression are still synchronous calls, but [`co_await offload(fn, args...)`](./coroutines.md#offloading-blocking-work) now runs any of them on a small pool and resumes the coroutine on its own loop, which keeps turning meanwhile — the hand-rolled "thread you own" this page used to prescribe, built in.

**Prerequisites:** [C++20 coroutines](./coroutines.md) · [The async runtime](./async_system.md) — **See also:** [Transports](./transports.md) · [QUIC](./quic_transport.md) · [qb-io utilities](./utilities.md)

## What *does* have a coroutine form

The complete list, and it is short. Everything else in `qb-io` reaches coroutines only through one of these.

| Spelling | Parks on | Declared |
|---|---|---|
| `co_await sleep(qb::duration)` | a `ev_timer`; a non-positive duration is a cooperative yield with no timer at all | `coroutine/utils.h:101` |
| `co_await wait_readable(fd)` / `wait_writable(fd)` / `wait_for_io(fd, events)` | a `ev_io` watcher on a **raw descriptor** | `coroutine/utils.h:126`, `:157`, `:180` |
| `co_await tcp::connect<Transport>(uri, timeout, verify_peer)` | the callback connector's completion | `async/tcp/connector.h:1185` |
| `co_await tcp::starttls_connect<Transport, Negotiator>(uri, timeout, verify_peer)` | the same, plus an in-band TLS upgrade | `async/tcp/connector.h:1463` |
| `co_await async_awaiter<T>(start_op)` | whatever callback you hand it | `coroutine/awaiter.h:627` |
| `co_await offload(fn, args...)` | a pool thread running the call; the coroutine resumes on its own loop | `coroutine/offload.h:302` |

Everything above `wait_readable` in the stack — sessions, servers, acceptors, the QUIC endpoint — is **callback-driven by construction**, and the bridge back into a coroutine is `async_awaiter<T>` or a hand-rolled awaiter of the same shape. That is not an accident of implementation: a session's bytes belong to a protocol, and a protocol's `onMessage()` is a `void` function called from inside the read loop. There is no point in that chain where the framework could suspend on your behalf without deciding *which* message you were waiting for.

## Accept has no awaiter

There is no `co_await tcp::accept(listener)`. The acceptor is a full CRTP component — `input<acceptor<Derived, Prot>>` composed with the accept protocol (`src/qb/io/async/tcp/acceptor.h:50-52`) — whose product is a `tcp::socket` delivered to `on(Protocol::message&&)`.

The structural reason is that "accept" is not a suspension point with one answer. A listener produces an unbounded stream of sockets; a coroutine that awaited one would have to own the listener between calls, and the ownership question ("who holds the listener while nobody is awaiting?") is exactly what the acceptor component already answers. Nothing in the tree needs the other shape, so it does not exist.

If you want it in a `main()` or a test, `wait_readable` on the listening descriptor gives it to you in five lines:

```cpp
// src: derived from qb/tests/io/unit/coroutine/awaiter-protocol.cpp:780-799 (wait_readable on a raw fd)
#include <qb/io/async.h>
#include <qb/io/tcp/listener.h>

using namespace qb::io::async;

task<void> accept_loop(qb::io::tcp::listener &lst) {
    lst.set_nonblocking(true);
    for (;;) {
        co_await wait_readable(lst.native_handle());
        qb::io::tcp::socket sock = lst.accept();   // not open when the accept failed
        if (sock.is_open())
            handle(std::move(sock));
    }
}
```

Two caveats that the acceptor component handles for you and this loop does not: a transient `ECONNABORTED`, `EPROTO` or fd-table exhaustion is a normal condition and must be retried rather than treated as a listener failure (`src/qb/io/transport/accept.h:97-111` is where the component remaps them), and the accepted socket's handle has to be released into whatever owns the session next (`src/qb/io/transport/accept.h:123-125`). Inside the runtime, use `qb::io::use<...>::tcp::acceptor` — see [Transports](./transports.md#acceptance-transport-qbiotransportaccept).

## A session has no `co_await read()`

Nothing lets you write `auto msg = co_await session.next_message()`. Bytes arrive at the `io` base's `on(event::io const &event)` handler (`src/qb/io/async/io.h:4214`), are framed by the active protocol in `process_messages()` (`:3960`), and are delivered synchronously to your `on(Protocol::message&&)`. The read loop drains every complete frame in the buffer before returning.

The bridge in the other direction is the one qbm's three modules use, and it is worth naming because it is the pattern: a request is written, its completion callback is stored, and an awaiter parks the coroutine until that callback fires. `async_awaiter<T>` does this generically (`src/qb/io/async/coroutine/awaiter.h:627-709`), and the modules hand-roll the same shape when they need a richer result type. See [C++20 coroutines](./coroutines.md#bridging-a-callback-api) for the mechanics and the lifetime rules.

## QUIC has no coroutine surface at all

Not one `co_await`, `co_return`, `task<` or awaiter appears in any of the eight QUIC sources — `src/qb/io/quic.h`, `quic.cpp`, `quic/types.h`, `quic/backend.h`, `async/quic.h` and the five headers under `async/quic/`. The whole surface is callback and virtual dispatch: `endpoint::dispatch(event::…)` overloads (`src/qb/io/async/quic/endpoint.h:238-253`) forwarded to your class by `requires`-guarded detection.

Three properties of the design make an awaiter genuinely hard here, and they are visible in the code rather than being a matter of taste:

- **There is no per-stream descriptor.** One UDP socket feeds `_backend->on_udp_datagram(...)` for every connection and every stream (`src/qb/io/async/quic/endpoint.h:1694-1695`). `wait_readable` has nothing to park on.
- **`event::stream_data::payload` is a borrowed view.** The backend batches every connection's events into one vector that the endpoint drains in a single loop, and the payload is a `std::string_view` into that vector (`src/qb/io/async/quic/endpoint.h:1030`). It cannot survive a suspension, so an awaiter would have to copy every frame before parking — which is exactly what the protocol layer already lets you decide for yourself.
- **Resuming inside the drain is the bug the endpoint guards against.** `drain_backend_events` refuses to re-enter, setting `_drain_events_again` and returning instead (`src/qb/io/async/quic/endpoint.h:812-855`); the header calls the alternative "the root of a whole class of UAF / buffer-underflow bugs". A coroutine resumed mid-drain is precisely that re-entrancy.

Use the callback surface, and if you want coroutine ergonomics on top of it, park on your own `async_awaiter<T>` that a `dispatch(event::stream_data)` handler completes — after copying the payload.

## Signals are a watcher, not an awaitable

`event::signal<Sig>` wraps a libev `ev::sig` watcher (`src/qb/io/async/event/signal.h:82`) and is delivered like any other event: register it, implement `on(event::signal<SIGINT>&)`. There is no `co_await wait_signal(SIGINT)`.

Under `qb-core` you do not use it directly at all: `qb::Main` installs the process-level handler and turns a raw signal into a `SignalEvent` broadcast, one per signal raised (repeats of the same signal between two passes coalesce), which reaches actors through `onSignal` / `kill()` (`src/qb/core/VirtualCore.cpp:1696-1729`). That is the supported path, and it is an actor-tier concern.

## File I/O is watched metadata plus a blocking read

This one is a **capability gap, not a documentation gap**, and it is the one most likely to bite on a `VirtualCore`.

`async::file<Derived>` is `file_watcher<Derived>` composed with `transport::file` (`src/qb/io/async/file.h:44-46`). Two things follow:

- **The notification is a `stat()` comparison — inotify-woken on Linux, polled elsewhere.** `file_watcher::start(path, interval)` arms a libev `ev::stat` watcher, which compares two `stat()`s of the path. On Linux qev also adds an inotify watch: for a path on a filesystem libev knows to be local — ext2/3/4, xfs, btrfs, tmpfs, ramfs, jfs, reiserfs, fat, ntfs — a change wakes the loop at once and `interval` is not used (`infy_add` in `src/qb/ev/ev.c`); on any other filesystem (overlayfs, NFS, CIFS, 9p, FUSE, ZFS, …) inotify still catches local writes and the path is also `stat()`ed every `interval` for what it cannot see, and where inotify cannot be set up at all (the per-user watch limit, say) it is polling alone. On macOS and Windows it is always polling: one `stat()` per `interval`, 100 ms by default (`src/qb/io/async/io.h:764`), and libev raises any interval under ~0.107 s to that floor (`MIN_STAT_INTERVAL`, applied in `ev_stat_start`). Where it polls, a shorter interval costs CPU proportionally. Nowhere does the event carry an inotify, FSEvents or `ReadDirectoryChangesW` record: it is the previous and the current `stat`.
- **The read is synchronous.** When the watcher reports growth, `read_all()` loops `Derived.read()` until the file is drained, or until its input buffer holds the read cap with nothing framed, where it returns `-1` and the watcher stops -- until 3.4 it read on for ever there -- and a message whose handler throws is skipped and the read goes on -- the file is one stream others write; it terminated the process until 3.4 (Huly QB-1283) (`src/qb/io/async/io.h:811-870`), and that read is `qb::io::sys::file::read`, an ordinary blocking descriptor read (`src/qb/io/system/file.h:166`). `transport::file::write()` is just as synchronous: it commits `out()` with the descriptor's ordinary blocking `write` (`src/qb/io/stream.h:491-507`) -- until 3.3 an override made it a placeholder that returned `0` and wrote nothing.

On a page-cached local file the read returns without ever blocking and none of this is observable. On a cold file, a network filesystem, or a slow device, the `VirtualCore` thread stops inside `read()` — every actor on that core with it, and with no diagnostic, exactly as described for [`run_sync`](./async_system.md#run_sync-and-run_for-block-the-calling-thread).

What to do about it, in order of preference: read the file **before** `qb::Main::start()`, where the thread is yours; or read it on the offload pool — `co_await ctx.offload(...)` from the actor's coroutine, the contents handed back as a value ([Offloading blocking work](./coroutines.md#offloading-blocking-work)); or accept the stall knowingly for a small, warm, local file. `qb::io::sys::file_to_pipe` (`src/qb/io/system/file.h`) is the one-call read for the first two.

## Hostname resolution is synchronous — including inside `co_await tcp::connect`

`qb::io::socket::resolve` and its `_v4` / `_v6` / `_v4to6` siblings call `getaddrinfo` directly (`src/qb/io/system/sys__socket.h:1499-1542`), an empty name excepted: refused, EAI_NONAME, never looked up (3.4, Huly QB-1284; macOS answers "" with loopback). `getaddrinfo` is a blocking call: on a cache miss it does network I/O and can take as long as the resolver takes.

That matters more than it first appears, because the resolution is on the **coroutine** connect path too. `co_await tcp::connect(uri)` calls `await_suspend`, which runs the callback `connect` overload synchronously — that overload builds a `connector` and calls `run()` before returning (`src/qb/io/async/tcp/connector.h:843-847`). `run()` resolves a hostname URI with `tcp::resolve_endpoints` (`src/qb/io/async/tcp/connector.h:592`), which walks `resolve_i` for every address of the URI's family before the first non-blocking `connect` syscall (`src/qb/io/tcp/socket.cpp:96-106`). **The DNS lookup therefore happens before the coroutine ever parks**, on the loop thread. What the connector does with the list since 3.3 is the other half: it tries the addresses in order, and one that refuses, fails or does not answer within its share of the deadline gives way to the next (Huly QB-164) -- a dead address in a DNS round-robin no longer fails the connect.

There is no asynchronous resolver in the tree, so the honest options are:

- Connect to an **endpoint** rather than a hostname where you can. `n_connect(endpoint const&)` performs no lookup (`src/qb/io/tcp/socket.cpp:268`), and `qb::io::endpoint::as_in(host, port)` accepts a numeric address.
- Resolve on the offload pool, then connect to the addresses it returns, with the same fallback -- the lookup blocks a pool thread, not the loop:

  ```cpp
  // src: derived from qb/src/qb/io/async/coroutine/offload.h:302 (offload), qb/src/qb/io/system/sys__socket.h:1449 (resolve_v4), qb/src/qb/io/async/tcp/connector.h:1208 (connect over a list)
  auto endpoints = co_await qb::io::async::offload(
      [](std::string host, unsigned short port) {
          std::vector<qb::io::endpoint> out;
          qb::io::socket::resolve_v4(out, host.c_str(), port);   // getaddrinfo, on a pool thread
          return out;
      },
      std::string{"example.com"}, static_cast<unsigned short>(443));
  auto socket = co_await qb::io::async::tcp::connect<qb::io::transport::stcp>(   // tried in order
      std::move(endpoints), "example.com", std::chrono::seconds{5});              // the name: SNI + verification
  ```
- Resolve once, at startup, and cache the `endpoint`.
- Accept the stall where the thread is yours to block — a `main()`, a CLI, a test fixture.

## Cryptography and compression are CPU work on the calling thread

Neither is asynchronous and neither can be, because neither is waiting for anything — they are computation. The point is only that the computation is charged to whichever thread runs it, and on a `VirtualCore` that is every actor on the core.

Key derivation is the case worth stating explicitly: PBKDF2, HKDF and Argon2 are *deliberately* slow, and their cost is a parameter the caller chooses. An iteration count sized for a login endpoint is milliseconds of wall time on the core, per call. Compression and decompression scale with payload size the same way.

The remedy is the same shape as for file I/O: do it before the engine starts, run it on the offload pool — `co_await ctx.offload(...)`, the derived key or the compressed bytes handed back as a value — or size the work so the stall is acceptable. See [qb-io utilities](./utilities.md) for the surfaces themselves.

## The shape of the rule

Everything on this page reduces to one question, and it is the same question [`run_sync`](./async_system.md#the-rule) asks: **whose thread is this?**

Outside the engine — a `main()`, a test, a CLI, a setup step — the thread is yours, blocking it is honest, and the absence of an awaiter costs you nothing but syntax. Inside an actor the thread is a `VirtualCore` shared with every actor on it, and each of these gaps becomes a latency source that no test will show you, because the loop keeps turning and the socket keeps answering while your actors do not. `offload` changes whose thread blocks: the pool's, never the core's.

## See also

- [C++20 coroutines](./coroutines.md) — the awaitables that *do* exist, what each one does on cancellation, and [`offload`](./coroutines.md#offloading-blocking-work) for a call that blocks.
- [The async runtime](./async_system.md) — the loop turn, and why blocking the calling thread inside an actor costs what it costs.
- [Transports](./transports.md) — the callback components that cover accept, sessions and servers.
- [Native QUIC and HTTP/3 transport](./quic_transport.md) — the callback surface QUIC does have.
- [qb-io utilities](./utilities.md) — crypto, compression, URI parsing and the synchronous file helpers.
