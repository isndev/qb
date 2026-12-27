# qb-io invariants: threading, lifetime, and ownership

> **Audience:** Contributor · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported)

The rules the asynchronous stack assumes — one event loop per thread, where
callbacks run, when objects may be destroyed, and who owns each socket — with
the header and line that enforces each one.

**Prerequisites:** [Core concepts](../2_core_concepts/), [Asynchronous I/O](../3_qb_io/) —
**See also:** [Public API overview](./api_overview.md), [Core invariants](./core_invariants.md),
[Glossary](./glossary.md)

## Summary

`qb-io` achieves thread safety through isolation, not locks. Every event loop,
socket, session, timer, watcher, and coroutine scheduler belongs to exactly one
thread for its entire life. There are no mutexes on the I/O hot paths because
there is never more than one thread touching a given object.

This page is the reference contract for that model. Each invariant below is a
rule a change must not break; breaking one does not usually fail to compile — it
produces a silent data race, a dangling pointer, or a double free that survives
testing and surfaces in production. Read it once before you write protocol,
transport, session, or coroutine code, and consult it when something built on
`qb-io` crashes in a way that does not reproduce under a debugger.

The invariants are grouped by subsystem. Each bullet cites the header that owns
the rule as `path:line`. Where a claim is enforced by a single enum, constant,
or function, that symbol is named so you can verify it directly.

---

## 1. Thread model — one listener per thread

- Each thread owns **exactly one** `qb::io::async::listener`, reachable through
  the `thread_local` static member `listener::current`
  (`src/qb/io/async/listener.h:262,288`). Under `qb-core`, every `VirtualCore`
  worker thread has its own `listener::current`; the worker installs it before
  any I/O object is constructed on that core.
- Every async object — `async::input<>`, `async::output<>`, `async::io<>`,
  the `async::tcp` / `async::udp` clients and servers, `with_timeout<>`,
  `Timeout<F>`, `ScopedTimeout<F>`, and the file and directory watchers — binds
  to `listener::current` **at construction**. `async::base` registers its libev
  watcher in its constructor and stops + unregisters it in its destructor
  (`src/qb/io/async/io.h:468-469`, `:480-481`). The object **must be constructed and
  destroyed on the same thread**; the libev watcher is not cross-thread safe.
- The listener is **never locked**. All event handlers (`on()` methods) run
  sequentially on the listener's own thread, so I/O state needs no mutex or
  atomic (`src/qb/io/async/listener.h:245-247`). This is a strictly stronger and
  strictly single-threaded guarantee than `std::thread`-safety: `qb-io` objects
  are *not* `std::thread`-safe, they are *thread-confined*.
- To reach an I/O object from another thread, go through the actor mailbox
  (`qb::Actor::push<>` / `broadcast<>`) — never through a raw pointer. The
  destination core dequeues and dispatches the event on its own thread.
- On Windows, the libev epoll backend is wepoll (IOCP). The loop must not run
  on one thread while another thread closes the same loop or its epoll handle
  (`src/qb/io/async/listener.h:250-252`). One thread per listener satisfies this
  contract; do not break it on Windows even for "read-only" access.

Moving an async object is also forbidden. `async::base` declares no move
operations of its own, and the embedded `_async_event` reference binds to the
original object's address (`src/qb/io/async/io.h:461`). Copy is blocked at the
derived `input`/`output`/`io` level; a move would corrupt the listener
registration. Hold these objects in place — by `shared_ptr`, in a session
registry, or as a member — never relocate them.

---

## 2. `async::init()` and listener teardown

- `qb::io::async::init()` is a deliberate **no-op**
  (`src/qb/io/async/listener.h:2470-2473`). `listener::current` is a
  self-initializing `thread_local`; `init()` exists only as an explicit
  "this thread uses qb-io" marker. It must **not** clear the listener: it is
  called from multi-threaded test fixtures that have already constructed objects
  in the same thread-local listener, and clearing would dangle their registered
  kernel events.
- To reset event-loop state (for example in a unit-test teardown), call
  `listener::current.clear()` directly — never via `init()`.
- `listener::clear()` (and the destructor) **detach** watchers without
  **deleting** them (`src/qb/io/async/listener.h:1441,1473-1474,1517-1519`). Each `async::base`
  still holds a reference to its embedded event, so the owning object's
  destructor performs the final unregister and delete. Deleting in `clear()`
  would leave a dangling `_async_event`.
- `clear()` runs the loop four times with `EVRUN_NOWAIT`, not `EVRUN_ONCE`,
  because under a monotonic-clock + timerfd libev build the loop can pick a
  multi-million-second wait time when `timercnt == 0`, which would wedge thread
  teardown (`src/qb/io/async/listener.h:1527-1532`). This is intentional; do not
  "simplify" it to a single `EVRUN_ONCE`.
- `clear()` runs no deferred callback. It holds the queue for the whole
  call and drops it on entry and again on exit, so work deferred while it
  tears down — by a released closure, by the capture of a loop-owned timer it
  destroys, by a coroutine its flush passes resume — is dropped and its captured
  state released, never run (`src/qb/io/async/listener.h:1453-1464,1535`; Huly
  QB-276). Called from a deferred callback, it also ends that drain — and every
  drain on the stack, when that callback runs under a turn another one opened
  (section 3): what it drops counts as taken off the queue, which is what each
  drain's bound is read against.
- A listener is not destroyed by one of its own deferred callbacks, unless that
  callback ends the process (`exit()`). The drain that runs the callback and
  the `run()` under it are member functions of the listener, and a blocking run
  has the loop's own frames on the stack: nothing can go on. A callback that
  destroys its listener and returns stops the process on a line that says so;
  until 3.4 the drain went on reading the freed object (Huly QB-1246).

---

## 3. Re-entrancy — never pump the loop from inside a handler

- `async::run` / `run_once` / `run_until` must **not** be called from inside a
  coroutine body or an actor handler that is already executing under
  `CoroutineScheduler::run_ready()`. `ensure_not_inside_ready_drain()` asserts
  in debug builds and throws `std::logic_error` in release
  (`src/qb/io/async/listener.h:2490`).
- The same applies to the synchronous coroutine bridges `run_sync()` and
  `run_for()` (`src/qb/io/async/coroutine/utils.h:307`, `:233`): they are for
  test setup/teardown and non-coroutine entry points only. Each calls
  `ensure_not_inside_ready_drain()` on entry, so a re-entrant call asserts in
  debug and throws `std::logic_error` in release
  (`src/qb/io/async/coroutine/utils.h:310`, `:234`). A second, deeper
  per-scheduler `in_run_ready_` guard inside `run_ready()` itself makes a
  nested drain a no-op: it resumes nothing and returns `0`
  (`src/qb/io/async/coroutine/scheduler.h:1130-1132`). That is what the member
  `listener::run()` meets when it is nested inside a drain — the library
  drains `Redis::await()` and `Transaction::await()` run one from a coroutine
  body: the pass runs its watchers and deferred callbacks and leaves the
  coroutines it made ready to the enclosing drain. Until 3.3 the guard
  asserted, and a debug build aborted there (Huly QB-253).
- When a **deferred callback** does pump the loop — `run_sync()`, `run_until()`,
  the member `run()`, a module's `await()`: a standalone program or a test, not
  an actor — that pump is a turn of its own, nested in the callback's. Its drain
  takes everything queued at that moment, what is left of the enclosing drain's
  snapshot included, in queue order, each callback once; the enclosing drain
  then runs only what is left of its own snapshot, never a callback queued after
  it began. One generation a turn holds inside the nested turn as outside it. So
  a deferred callback can run while another is on the stack, exactly as a
  watcher's handler can under a loop run from a handler: what a callback relies
  on across a pump of its own is the callback's to protect. And such turns nest
  as deep as the callbacks pump: N queued callbacks that each pump the loop are
  N turns deep on the stack when the last one runs, and the stack is the only
  bound. Until 3.4 a nested `run()` drained nothing, and a callback that waited
  by pumping for something `defer()` was to deliver — a connect refused at once
  is delivered that way — span for ever, the queue never empty and never drained
  (Huly QB-1246). Under a blocking run nothing queued waits on the poll either:
  `defer()` feeds the in-loop drain, unless that drain is running a callback at
  that moment — what is deferred under it is served by the drain's own re-arm,
  or by the tail of the pump it was deferred in — and a blocking run opened from
  a callback being drained hands the queue to that drain on entry. While a
  blocking run is on the stack the in-loop drain serves every pass of the loop,
  those of a non-blocking pump run from one of its handlers included: there two
  generations are a poll of the loop apart.
- A **break** (`listener::break_one()`, `async::break_parent()`) is for the
  innermost run that only a break ends — `run()` with no flag — and that run
  keeps it. The loop itself holds a break for the `ev_run` in progress only, and
  a pump begins one at every pass: a break asked while a handler or a deferred
  callback of the run pumped, or before one pumped in the same iteration, was
  lost until 3.4, and the run never ended. Since 3.4 a callback queued behind
  one that pumps runs inside the pump, where it used to run after it, in the
  run's own drain (Huly QB-1246). The run now ends, before it polls again, once
  whatever pumped has returned to it: a deferred callback of the run, whatever
  it pumped with; a watcher's handler that pumped with the library's pumps
  (`async::run(flag)`, `run_once()`, `run_until()`, `run_for()`, `run_sync()`,
  a module's `await()`) or with `EVRUN_ONCE` turns. A pump written by hand over
  `run(EVRUN_NOWAIT)` in a handler ends with `listener::relay_break()`; without
  it the run does not end when that handler returns: the request stays kept, and
  is said again only the next time the run itself drains a deferred callback, or
  one of those pumps returns to it. Under a pass of another pump it is not said
  again: a break there ends that pass and nothing else — which `break_one()`
  itself still does to the pass it is asked under, as it always did. A
  run of that kind opened under another is ended by its own break alone; a
  break names no run, though, and a deferred callback that such an inner run
  drains asks its break of the inner run. `loop().break_loop(ev::ALL)`, the
  loop's own call, is not kept.
- `input` / `io` add a second, single-thread re-entrance guard: `on(event::io)`
  returns immediately when `_on_message` is already set, preventing recursive
  message processing within the same thread; the flag is the read pass's own
  -- since 3.4 `start()` and `reset_io_state()` no longer zero it, so a handler
  that re-arms its component stays guarded until it returns
  (`src/qb/io/async/io.h:3357-3366`). This is intra-thread re-entrance
  protection, not cross-thread synchronization.

> **`run_once()` footgun.** The bundled libev disables timerfd by default — the
> `QB_EV_USE_TIMERFD` CMake option is `OFF` (`src/qb/ev/CMakeLists.txt:84`).
> Built with `-DQB_EV_USE_TIMERFD=ON` and with only `ev_io` watchers active
> (no heap timers, `timercnt == 0`), a single `run_once()` can block for libev's
> internal maximum wait time. Drive manual pumps with `run_until(...)` or
> `run(EVRUN_NOWAIT)` instead (`src/qb/io/async/listener.h:2557-2560`).

---

## 4. Timers, `async::callback`, and ownership of timeouts

- `async::callback(func)` with no duration, or with a non-positive duration,
  runs `func()` **inline immediately** — not on the next loop iteration
  (`src/qb/io/async/io.h:1967-1969`, `:1945-1946`). `Timeout<F>` and `ScopedTimeout<F>`
  mirror this fire-immediately semantics in their constructors.
- `async::callback(func, timeout)` with a positive duration creates a
  self-deleting `Timeout<F>` on the heap, which registers a libev timer.
  `Timeout<F>` owns its own lifetime and calls `delete this` when it fires
  (`src/qb/io/async/io.h:1920`). Do not store, delete, or otherwise hold a
  `Timeout<F>` — it is fire-and-forget by design.
- For a timer you can **cancel or own**, use `async::scoped_callback(...)` /
  `ScopedTimeout<F>` (`src/qb/io/async/io.h:1998,2080`). These are caller-owned
  via `unique_ptr`; cancellation is destroying or reusing the object. They do
  not participate in the `delete this` dance.
- `Timeout` and `RegisteredKernelEvent` use per-instantiation, thread-local LIFO
  freelists (custom `operator new` / `operator delete`). A steady-state
  `callback()` performs **zero** `malloc`/`free` once the pool is warm
  (`src/qb/io/async/io.h:1829-1847,1867-1869` and `src/qb/io/async/listener.h:405-413,425-427`). At the thread's exit an RAII owner
  marks the pool unavailable and releases every parked aligned block. A later
  delete observes that mark and falls back to global aligned delete, so it never
  parks a block nothing would release. `ScopedTimeout` itself has no separate
  object pool; its registered watcher uses the watcher pool.
  (`src/qb/io/async/io.h:1795-1832,1855-1869`; `src/qb/io/async/listener.h:359-402,415-427`)
- All timeout, interval, and delay parameters in this layer are
  `qb::duration` (`std::chrono::nanoseconds`); the only raw `double` is libev's
  `ev_tstamp` (seconds) at the `qb::detail::to_ev_seconds` /
  `from_ev_seconds` seam (`src/qb/io/async/io.h:559`). The retired
  pre-2.0 capitalized time identifiers appear nowhere in this layer and must
  never be reintroduced; the canonical vocabulary is `qb::duration`,
  `qb::mono_time`, and `qb::wall_time`
  (`src/qb/system/time.h`).

> Every `event::timer::start()` / `again()` refreshes libev's cached monotonic
> "now" (`ev_now_update`) before arming (`src/qb/io/async/event/timer.h:84`), so
> a timer scheduled after the owning thread blocked outside the loop — or on a
> core that has not run its loop for a while, which since 3.2 is any core with
> nothing due (QB-190) — does not expire far earlier than requested;
> `callback()` and `with_timeout` arm through it.

---

## 5. CRTP dispatch and user `on()` overrides

- Dispatch between the framework bases (`async::tcp::server`,
  `async::tcp::acceptor`, `async::input`/`output`/`io`) and the user's
  `_Derived` class is resolved **at compile time** via CRTP plus trait
  predicates such as `qb::has_on<T, Event>`
  (`src/qb/utility/type_traits.h:827`).
- The framework dispatches most lifecycle events as **rvalues** — for example
  `event::disconnected` is delivered with `std::move`. A user handler must use a
  compatible signature: `on(event::X&&)` or `on(const event::X&)`. A plain
  `on(event::X&)` (non-const lvalue reference) will not bind and is treated as
  *no override* (`src/qb/utility/type_traits.h:868`).
- A `private` or `protected` handler is just as invisible unless its class
  befriends the detector — `friend struct has_method_on<Self, void, Event>;` —
  because the detection is written in that struct, not in the base that
  dispatches: befriending the base is not enough. `qb::has_own_on` reads the same
  struct (`_qb_detect_own`, `src/qb/utility/type_traits.h:744-753`), so one
  friend declaration serves both (Huly QB-252). `qb/scripts/check-handler-access.py`
  refuses both shapes, the lvalue handler and the unbefriended private one.
- When a CRTP base needs to decide whether `_Derived` **genuinely overrides** a
  handler (rather than merely inheriting the base fallback), use
  `qb::has_own_on<Derived, Base, Event>`
  (`src/qb/utility/type_traits.h:920`), **not** `qb::has_on`. `has_on`
  evaluates `true` for the inherited overload, so using it to drive a
  `static_cast<Derived&>(*this).on(e)` re-dispatch produces silent infinite
  recursion (`src/qb/utility/type_traits.h:827`).

---

## 6. Disconnect reasons and the dispose self-guard

- Disconnect reasons are the strongly-typed enum `disconnect_reason`, with
  underlying type `int` for ABI compatibility with the historical raw-integer
  field (`src/qb/io/async/event/disconnected.h:45`):

  | Constant | Value | Meaning |
  | --- | --- | --- |
  | `peer_closed` | `0` | Normal shutdown — peer closed, or the local side closed cleanly. Generated automatically on kernel EOF. |
  | `user_initiated` | `1` | Explicit `disconnect()` from user code, or a handler that closed its object's transport itself. |
  | `protocol_error` | `-1` | Protocol marked itself `not_ok()`, in a handler or outside one, or none is left. A datagram object drops the datagram its protocol refuses and goes on. |
  | `message_too_large` | `-2` | DoS guard: message exceeded `max_message_size()`. A datagram object drops that datagram and goes on. |
  | `buffer_overflow` | `-3` | DoS guard: read or write buffer exceeded the configured cap. |
  | `handler_error` | `-4` | An exception escaped one of the connection's handlers that qb-io dispatched -- `on(message)` through its protocol, `on(pending_read)`, `on(eof)`, `on(pending_write)`, `on(eos)`, its own `with_timeout` timer --, or its server's `on(Session&)` hook; logged with its `what()`, the connection ended as by a `disconnect()` with this reason (Huly QB-1283). A datagram object is not ended: it drops that datagram. |

  Positive codes are application-defined; the negative codes are framework-
  reserved and set automatically by the read/write/publish DoS guards. Prefer
  the strongly-typed `disconnect(disconnect_reason)` overload over a raw integer.
- `disconnect(0)` is remapped to `user_initiated` (`1`) because internally
  `_reason == 0` is the sentinel for "no disconnect pending"; the `peer_closed`
  (`0`) code is generated automatically on kernel EOF
  (`src/qb/io/async/io.h:3062`).
- A handler of an object that closes its transport, by `close()` or
  `transport().close()`, ends the object as it returns (since 3.4, Huly QB-1424):
  `user_initiated`, or the reason a `disconnect()` gave. Nothing more is read or
  written, and no other handler is called before `on(event::disconnected)`, not
  for a message that waits behind either: the number of the descriptor may be
  another object's already. An object on two io bases is told on each. An
  object that handler stopped is told nothing, and nothing of what it had queued
  is written; one it connected and started again does not end. Closed from
  elsewhere, the transport tells its object nothing: `disconnect()` does.
- `dispose()` is **idempotent** — guarded by `_is_disposed`, it runs once
  (`src/qb/io/async/io.h:3699-3702`). It fires `on(event::disconnected)` if the
  derived class implements it; for a server-owned object it then stops the
  watcher and notifies `server().disconnected(id())`, otherwise it stops the
  watcher, ends the transport and fires `on(event::dispose)`.
- A standalone object's `dispose()` **ends its transport** once the watcher is
  stopped (`src/qb/io/async/io.h:7327-7333`), after `on(event::disconnected)`
  — which still sees it as the connection left it — and before
  `on(event::dispose)`, the one hook that may free the object -- but an
  object derived from `destructible_in_handlers<T>`, which may be freed in
  any of its handlers (3.4, `src/qb/io/async/destructible.h:478-503`)
  (`src/qb/io/async/teardown.h:434-488`). Who ended the connection is read
  before the hooks run (`src/qb/io/async/io.h:7249-7254`): no reason of the
  object's and a protocol still ok mean the peer's EOF or a socket error did,
  and the transport is closed — `disconnect()` when it has one, then
  `close()` — so a client whose peer hung up keeps no CLOSE_WAIT socket.
  When the object ended it (`disconnect()`, a framing error, the end of
  `close_after_deliver()`), the descriptor **leaves the object for its
  thread's loop** (`src/qb/io/async/teardown.h:434-488`): the loop
  shuts the sending side down — the peer reads EOF once everything queued
  has left, and nothing is reset — reads and drops what the peer still
  sends, its reads never waiting (`MSG_DONTWAIT` on POSIX) and the mode set
  only for a transport its object never started (3.4, Huly QB-1284), and
  closes on the first of the peer's EOF, a socket error,
  `linger()` (2 s by default) or 16 MiB dropped
  (`src/qb/io/async/lingering_close.cpp:214-256`). A close there would
  reset a peer whose bytes are still unread: its next send fails, and on
  Windows it also drops what it received and has not read yet. The
  transport is closed for the object from `dispose()` on —
  `transport().is_open()` is false in `on(event::dispose)`, which reads no
  peer from it — so the object is destroyed or connected again at once; a
  TLS socket detaches its `SSL` object from the descriptor it gives away
  (`src/qb/io/tcp/ssl/socket.cpp:1441-1448`). A size guard of the io
  (`message_too_large`, `buffer_overflow`) and a `linger()` of zero close at
  once (`src/qb/io/async/teardown.h:273-279`); a listening socket has no
  sending side, so an acceptor keeps its socket and its port, and a
  datagram object keeps its socket. In 3.3 the half-closed descriptor
  stayed in the object until its destruction or its next transport: a peer
  that kept writing blocked for ever (Huly QB-1270). Before 3.3 the
  transport was left as it was: the peer of a `disconnect()` never saw EOF
  (Huly QB-1060). Closing it again from a hook is harmless; a transport
  installed from inside `on(event::disconnected)` is the one ended, so the
  next connection's is installed once `dispose()` has returned.
- A socket the loop is **closing after its peer** is that thread's: a read
  watcher and a timer of its loop. A blocking `async::run()` returns when
  the last one is gone — `linger()` later against a peer that stays silent,
  at once when the peer closes or `linger()` is zero; the bound runs on the
  loop, so a thread that stops running it keeps the descriptor until one
  pass, `listener::clear()` or the thread's end. A loop holds at most 64 of
  them — one more closes one at once, the oldest that ended by a TLS
  alert, else the oldest
  (`src/qb/io/async/lingering_close.cpp:46`) — and reads at most
  16 MiB of each (`src/qb/io/async/lingering_close.cpp:58`); a TCP
  connect or an `accept()` the system refuses for lack of descriptors closes
  them all at once and is made again
  (`src/qb/io/async/lingering_close.cpp:268-274`) — except an `accept()`
  on macOS, where the system has already closed the connection it
  refused: its error is returned, and the next connection finds the
  descriptors.
- A **TLS connection** this side ends is told so: one `close_notify` alert
  before the FIN, never waiting for the peer's (Huly QB-1270). A peer that
  reads the FIN without it cannot tell a stream its sender ended from one
  something cut, and OpenSSL 3 reports an unexpected EOF. The io object
  decides (`src/qb/io/async/teardown.h:292`): the alert when it
  ended the connection and wrote everything it had queued — before the
  descriptor goes to the loop
  (`src/qb/io/async/teardown.h:463-469`), before the half-close of
  a lingering `close_after_deliver()`
  (`src/qb/io/async/teardown.h:361-365`), or from the socket's
  `disconnect()` when a session, or a stream with nothing left to write,
  closes with its destructor; none
  when output is still queued, which is dropped — that stream is cut,
  whoever ended the connection; a peer that ended the TLS session with its
  own `close_notify` and finds nothing dropped is answered with this side's,
  and nothing is written after a reset
  (`src/qb/io/async/teardown.h:329-334`). What is queued is
  read before `on(event::disconnected&&)` runs and again after it
  (`src/qb/io/async/io.h:7251`), and the stream is judged
  before it: a hook that empties the queue, or closes the transport itself,
  does not make a cut stream whole. One write on a non-blocking
  socket, never retried: a socket that cannot take it is closed without it.
  OpenSSL is told the session ended on every close, so a saved session
  resumes (`src/qb/io/tcp/ssl/socket.cpp:1382-1416`).
- A **server session** is released by its server whoever ended the
  connection, its watcher stopped first
  (`src/qb/io/async/io.h:7287-7323`): a disposed session somebody
  still holds — `server.session(id)` is a `shared_ptr` — was dispatched on
  every loop pass until it was let go. One that ended its own connection
  (`disconnect()`, a framing error) with everything it had queued written
  also gives its descriptor to the loop, as a standalone object does, so
  its peer reads its last bytes instead of a reset (Huly QB-1270) -- before
  the server is told: a `disconnected(id)` override that looks the session
  up finds its transport closed and no peer. Not a session that
  lingered through `close_after_deliver()`, not one a size guard ended, not
  with a `linger()` of zero, and not one with output still queued: those
  close with the session, and what was queued is dropped with it — the
  bound on resources wins over delivery there; `close_after_deliver()` is
  the path that waits.
- A session a server accepted **closes after its peer** when its
  `close_after_deliver()` has delivered everything (Huly QB-1089): after
  `event::eos` the write path begins a lingering close
  (`src/qb/io/async/io.h:4973-4975`) instead of disposing — the sending side is shut
  down, the input is reset and only reads are watched
  (`src/qb/io/async/io.h:4892-4917`); every later dispatch that reads or
  writes nothing drops what arrived (`src/qb/io/async/io.h:7110-7114`,
  `:4709-4724`) until the peer's EOF, a socket error or the bound —
  `linger()`, 2 s by default, `set_linger()` — ends it at the error label,
  which disposes as for any graceful close. A session whose read cap is 0
  can drain nothing: its linger ends at the first octet that arrives. The bound's timer only flags the
  expiry and feeds the watcher (`src/qb/io/async/io.h:5008-5015`): the
  session, which owns the timer, is never disposed from under it. `dispose()`
  releases the timer whatever ended the linger (`src/qb/io/async/io.h:7252`),
  `disconnect()` still aborts at once, a server's teardown destroys a lingering
  session with no wait, and `extractSession()` takes one out of it
  (`src/qb/io/async/io_handler.h:245-246`), once the session's
  `on(event::extracted&&)` has returned: one that throws reaches the caller and
  leaves the session registered, its close still bounded (3.4, Huly QB-1352).
  Closing at once closed a socket
  with unread input: the reset failed the peer's send, and on Windows dropped
  the answer it had received and not read.
- `dispose()` **completes even when a hook throws.** Both hooks run inside
  `detail::run_teardown_hook` (`src/qb/io/async/teardown.h:66`), which
  contains what they throw and logs it (WARN, with `what()`), so the steps
  after them always run: the watcher is stopped, or the session handed back to
  its server. The server's own `disconnected(id)`, which runs its code before
  it calls the registry's, is contained and logged the same way: when it throws
  first, the registry takes the session that ended out itself, that session
  alone (3.4, Huly QB-1352; a QUIC server's two-id form too). The exception is
  a server built on two registries whose session classes share one client class
  (`tcp::client<...>` named once for both): qb cannot tell which of them holds
  the session, logs the exception and leaves it there. A throw used to skip them. The listener contained it, so nothing
  crashed, and the object was left half torn down: its watcher armed on a
  disposed io — a readable fd then dispatched it on every pass, a loop spinning
  on nothing — or a session never returned to its server (Huly QB-256). The
  same containment keeps `disconnect_now()`, which is `noexcept`, out of
  `std::terminate`. An acceptor with no `on(event::disconnected)` of its own
  logs a CRIT line, as `tcp::server` does; it used to throw.
- For the entire duration of `on(event::io)`, the handler holds a
  `std::shared_ptr<void> _self_guard` to itself — acquired before any branch
  that can reach `dispose()` (`src/qb/io/async/io.h:3355-3377,6871-6902`). This means a user
  who releases the last external `shared_ptr` from inside `on(disconnected)`
  cannot trigger a use-after-free in the rest of `dispose()`. The guard is typed
  `shared_ptr<void>` so it works even when `_Derived` inherits
  `enable_shared_from_this<Base>` with `Base != _Derived` (the HTTP CRTP session
  case). Do not remove or narrow this guard.

> All three destruction paths — peer close, framework-detected protocol or
> size violation, and explicit `disconnect()` — run **inside the listener
> callback on the owning thread**, never from another thread and never from an
> unrelated object's destructor.

---

## 7. Sessions in `io_handler<Session>`

- `io_handler::registerSession` enforces the session cap **before** allocation
  (`src/qb/io/async/io_handler.h:1004-1007`). If `max_sessions() > 0` and the
  registry is full, it closes the incoming I/O (which already owns an open fd,
  and possibly an `SSL*`) and returns `nullptr` — no `Session` is allocated. This
  prevents a connection flood from amplifying into heap pressure.
- The cap is **opt-in**. `max_sessions()` starts at `QB_DEFAULT_MAX_SESSIONS`,
  which is `0` — meaning **unlimited** — for backward compatibility
  (`src/qb/io/config.h:235`). Set it explicitly with `set_max_sessions(n)`,
  or define `QB_DEFAULT_MAX_SESSIONS` before including the header, on any
  network-facing server.
- `extractSession()` **stops the session's watcher before its transport leaves**
  (`src/qb/io/async/io_handler.h:248-249`, 3.4): the descriptor is its
  next owner's from there. A session somebody still held -- a `shared_ptr` kept
  across a protocol upgrade -- kept its watcher on it: the peer's next octets
  dispatched it, its read of a transport it no longer had failed, and it was
  told it had disconnected, on a connection that went on under its new owner.
  Only the IO object leaves: input the session had read and not consumed stays
  in its buffer.
- `stream()` / `stream_if()` fan-out snapshots the sessions' owners into a block
  the registry keeps from one broadcast to the next (`session_registry::_scratch`,
  `src/qb/io/async/io_handler.h:161-176`), so broadcasting to N sessions
  costs O(N) reads, not O(N²) allocations. N is the sessions registered, not
  the slots the registry's table grew to: a broadcast that walks a table
  holding more than 64 slots a session plus 1 024 lists their ids beside it,
  and the next ones look each listed id up, the table deciding (3.4).
- A session's destructor may reach its server -- broadcast, walk `sessions()`,
  look itself up -- wherever the table lets its last owner go: the table takes
  the entry out before it destroys the session, and `~io_handler()` lets the
  sessions go while all of the registry lives and registers nothing after
  (3.4; 3.3 destroyed it twice). A copy of a registry carries its sessions and
  its cap, never its index; a move copies, the source keeping its own.

---

## 8. Protocol contract (`IProtocol`)

The protocol base class `IProtocol` / `AProtocol<_IO_>` lives in
`src/qb/io/async/protocol.h`. Every concrete protocol under
`src/qb/io/protocol/**` depends on it.

- `getMessageSize()` is expected to be a **pure query**
  (`src/qb/io/async/protocol.h:134-138`). The stream layer may call it many
  times per byte of input; an implementation must not mutate parser state,
  decrement a credit counter, or emit semantically meaningful side effects.
  Base protocols keep a resumable scan offset so re-invocation does not rescan
  from the start.
- It returns `IProtocol::kNoMessage` (`== 0`) when more input is needed, or the
  exact byte count of the next complete frame otherwise
  (`src/qb/io/async/protocol.h:104`, `:158`). Consumption happens when
  `onMessage(size)` is called with that size.
- A protocol signals an unrecoverable framing or parse error by calling
  `not_ok()`; the I/O component then closes the connection, and the protocol
  cannot be recovered (`src/qb/io/async/protocol.h:247-249`).
- `set_should_flush(bool)` controls whether the input buffer is flushed after
  each message (`src/qb/io/async/protocol.h:268-271`). `process_messages`
  snapshots the **old** protocol pointer and its `should_flush()` before calling
  `onMessage()`, because `onMessage()` may `switch_protocol()` (handshake or
  upgrade) or `clear_protocols()` — the flush must use the old protocol's policy
  (`src/qb/io/async/io.h:3129-3143`). A protocol cleared there is destroyed once
  the read pass has returned, never under its own `onMessage()`
  (`src/qb/io/async/io.h:3633-3634`; since 3.4, Huly QB-1278).
- **A protocol is not destroyed under a pass**: the read loop's dispatch, or
  one the component opened with `protocol_pass()` around a protocol member
  function it runs outside the read loop
  (`src/qb/io/async/protocol.h:766-785`; 3.4, Huly QB-1278). A
  `clear_protocols()` under either retires
  (`src/qb/io/async/protocol.h:678-684`), and the outermost pass ends what
  was retired. Outside any pass a clear destroys before it returns: code that
  runs its protocol from a hook, a timer or its own interface, and lets
  application code be reached from it, holds a pass.
- The `handshake` protocol is the documented exception to the pure-query rule:
  its `getMessageSize()` calls `transport().do_handshake()` (a side effect) and
  caches the result so the handshake step is never executed twice per buffer
  cycle (`src/qb/io/protocol/handshake.h:88`).

> **`event::eof` is not end-of-stream.** The event class is
> `event::input_drained`, with `using eof = input_drained` as a back-compat
> alias (`src/qb/io/async/event/eof.h:57,68`). It fires whenever a successful
> read empties the input buffer — even on a perfectly healthy, still-open
> connection. For an actual connection closure, handle
> `event::disconnected`, not `event::eof`.

---

### A component whose reading is suspended

`pause_reading()` / `resume_reading()` (3.4, Huly QB-1270; `async::io` and
`async::input`, stream transports) hold these, which the rest of this page
relies on:

- **No message reaches the protocol under a suspension.** The message whose
  handler suspends is the last of its read pass
  (`src/qb/io/async/io.h:6508-6523`); a dispatch that comes while suspended
  reads nothing for the application and is served, never an error
  (`src/qb/io/async/io.h:6918-6937`, `:5271-5306`).
- **`resume_reading()` never calls a handler.** What the suspension retained --
  octets the protocol has not seen; with none, no dispatch is asked for -- is
  sliced by a dispatch the resume asks of the loop
  (`src/qb/io/async/io.h:5210-5227`), before anything is read again, so the
  peer's end is seen after it, once. That slice is owed until it is made: a
  `stop()` that drops the dispatch, or a resume made while stopped, is made
  good by the next `start()` (`src/qb/io/async/io.h:5596-5601`).
- **Nothing re-arms readability for the application under a suspension**:
  `ready_to_read()`, a drain of the output, an empty write arm, output left
  queued, a `start()` (`src/qb/io/async/io.h:5615-5616`, `:5158-5162`).
  Readability is watched under a suspension only for a TLS handshake under
  way, a lingering close reading its peer out and a close under way
  (`src/qb/io/async/io.h:5175-5177`).
- **The state is the connection's.** One byte
  (`src/qb/io/async/io.h:397`) that lasts until the resume or until
  `dispose()` has told `on(event::disconnected&&)`, which still reads it
  (`reading_paused()`, `src/qb/io/async/io.h:7280-7283`), and that
  `reset_io_state()` and `reset_for_reconnect()` clear. `start()` neither sets
  nor clears it, and it does not follow an extracted transport.
- **A suspended component is not told that its peer closed** until it writes or
  resumes. An inactivity timeout is what bounds that.

## 9. Coroutine lifetimes

The coroutine layer (`src/qb/io/async/coroutine/**`) is a separate slice; see
the coroutine documentation for full semantics. The invariants that intersect
with I/O lifetime are:

- The entire layer is **strictly mono-thread (cooperative)**. One
  `CoroutineScheduler` belongs to exactly one thread — the VirtualCore worker or
  the listener's I/O thread (`src/qb/io/async/coroutine/scheduler.h:270-274`).
  Resuming or pushing from another thread is undefined behavior; cross-thread
  wake-ups go through the actor mailbox.
- A thread's scheduler is its `listener::current` loop's, created on first use:
  `coro_scheduler()`, or the first coroutine that needs one --
  `CoroutineScheduler::current()` and `schedule_via_current()` bind it when none
  is bound, so a waiter queued before anything bound a scheduler is drained by
  that loop. `schedule_via_current()` used to assert in debug and drop the
  handle in release, and `current()` to create a private scheduler no loop pumped
  (`src/qb/io/async/coroutine/scheduler.h:1279-1283`, `:2015-2051`).
- **Awaiters must remain alive until `await_resume()`**
  (`src/qb/io/async/coroutine/awaiter.h:30-33`). Never create a temporary
  awaiter that goes out of scope before resumption; watchers are stopped in
  `await_resume()` (or the awaiter destructor) precisely to avoid a
  use-after-free.
- `~CoroutineScheduler` destroys every coroutine it owns -- parked, queued
  and completed -- in sixteen passes at most. It **destroys nothing, and
  reports**, in the orders where destroying would run code that cannot run:
  after its thread's `listener::current`, on another thread than its own,
  from inside one of its own coroutines (`std::exit()` in a coroutine body),
  past the sixteenth pass for what those passes left (`src/qb/io/async/coroutine/scheduler.h`,
  `~CoroutineScheduler` and `must_abandon`). **Destroy a scheduler before its
  thread's listener, on the thread that built it**; a frame destroyed after
  its loop stops no watcher on freed memory (the loop detached it), and a
  request for the loop after it stops the process on a named line (Huly
  QB-1246).
- `spawn()` takes ownership of the coroutine handle and runs it to completion
  even if the original `task` object is destroyed
  (`src/qb/io/async/coroutine/scheduler.h:818-833`). Pass a callable to `spawn`
  **without invoking it** (`spawn(f)`, not `spawn(f())`): creating a coroutine
  from a temporary lambda with reference or loop-variable captures dangles after
  the first suspension. `spawn(Callable)` moves the closure into an owning frame
  (`src/qb/io/async/coroutine/scheduler.h:980-987`).

---

## 10. Socket and descriptor ownership

- `qb::io::socket` and `qb::io::sys::file` are **move-only RAII owners** of their
  native handle. Copy construction and assignment are deleted, and the
  destructor closes the handle (`src/qb/io/system/file.h:78-79`). File copy was
  removed deliberately to prevent two objects double-closing the same descriptor
  — a bug that on Windows raises a fast-fail and on Linux can close a descriptor
  another thread has since reopened.
- The transport sockets follow the same rule: `tcp::socket`, `udp::socket`,
  `ssl::socket`, and `ssl::listener` all delete the copy constructor and default
  the move operations; ownership of the native handle (and `SSL*`) transfers on
  move (`src/qb/io/tcp/socket.h:106-117`). `tcp::socket` inherits non-publicly
  from `qb::io::socket`, so only its re-exported accessors are public
  (`src/qb/io/tcp/socket.h:48`).
- A default-constructed socket is **uninitialized**; call `init()` before any
  connect/accept/read/write. The success conventions differ and cannot be
  treated uniformly (`src/qb/io/tcp/socket.h:139`,
  `src/qb/io/udp/socket.h:157`, `src/qb/io/tcp/ssl/socket.h:681`):
  - `tcp::socket::init(int af)` returns `int` (`0` = success).
  - `udp::socket::init(int af)` returns `bool` (`true` = success).
  - `ssl::socket::init(SSL*)` returns `void` and adopts the supplied handle.
- The accept transports **detach** the accepted handle rather than closing it.
  `transport::accept::flush()` / `saccept::flush()` call `release_handle()` on
  the accepted socket so it is *not* closed when the transport's internal
  `_accepted_io` is reused — the handle (and `SSL*`) has already been moved into
  the user session by the protocol layer
  (`src/qb/io/transport/accept.h:177-180`). An in-flight TLS handshake survives
  the detach.
- All socket timeout parameters are `qb::duration`
  (`std::chrono::nanoseconds`); a non-positive wait is clamped to "poll once"
  in the timed connect/recv/send paths (`src/qb/io/tcp/socket.h:167-170`).
  Timeout semantics are deliberately asymmetric: `ssl` timed connect bounds only
  the TCP phase (the TLS handshake is unbounded), and `udp::socket::read_timeout`
  returns `-ETIMEDOUT` on expiry (`src/qb/io/tcp/ssl/socket.h:703-705,729-731`,
  `src/qb/io/udp/socket.cpp:313`). A non-blocking TCP or UDP read with no data
  returns `-1` with a would-block error. A TLS read returns `0` for `SSL_ERROR_WANT_READ`
  (`src/qb/io/tcp/ssl/socket.cpp:1482-1485`). If it needs to write first, it returns `-1` with
  `EWOULDBLOCK` and sets `read_wants_write()`. Retry on writability (`src/qb/io/tcp/ssl/socket.cpp:1544-1546`).
- The `file_watcher<>` / `directory_watcher<>` **own the watched path string for
  the watcher's lifetime**. Their `start()` takes a `std::filesystem::path`, but
  qev's `ev_stat` stores the narrow `const char *` it is given **without
  copying** (`src/qb/ev/ev++.h:785`). `start()` therefore stashes
  `fpath.string()` in the watcher's own `_watched_path` member and passes
  `_watched_path.c_str()` to the watcher (`src/qb/io/async/io.h:2197-2205`, `:2406-2413`).
  Do not pass a temporary's `c_str()` straight to the underlying `ev::stat`, and
  do not reassign or shrink `_watched_path` while the watcher is armed — the
  pointer libev holds would dangle and the next stat poll would read freed memory.

---

## 11. DoS bounds

Buffer growth and message size are hard-capped to bound a malicious or buggy
peer's memory footprint (`src/qb/io/config.h:174-175`, `:250-251`, `:264-265`):

| Constant | Default | Enforced by |
| --- | --- | --- |
| `QB_MAX_MESSAGE_SIZE` | 100 MB | per-message cap; over-limit marks the protocol `not_ok()` and disconnects with `message_too_large` (a datagram object drops that datagram) |
| `QB_MAX_READ_BUFFER_SIZE` | 200 MiB | input buffer growth; a read takes at most the room left, and one that finds none returns `ErrBufferLimitExceeded` and disconnects with `buffer_overflow` |
| `QB_MAX_WRITE_BUFFER_SIZE` | 200 MiB | output buffer growth; over-limit makes `publish()` return `nullptr` and disconnects with `buffer_overflow` |

Setting a cap to `SIZE_MAX` disables that limit
(`src/qb/io/stream.h:212-213`, `:611-612`); it is discouraged for any network-facing
component.

---

## Appendix — diagnosing an invariant break

1. **Is the crash on the listener's thread?** Compare
   `std::this_thread::get_id()` inside the failing callback to the owning
   `VirtualCore`'s thread id. A mismatch means an object was constructed or
   destroyed on the wrong thread (§1).
2. **Is a watcher leaked?** `listener::current.size()` should be `0` at
   shutdown. A non-zero count points to an I/O object destroyed on the wrong
   thread, or a protocol that never unregistered (§1, §2).
3. **Is the freelist corrupted?** Temporarily remove the per-instantiation
   `operator new` / `operator delete` on `RegisteredKernelEvent<E,A>` /
   `Timeout<F>`. If the crash disappears, a double-free or wrong-size delete is
   hitting the pool (§4).
4. **Is `on(Event&&)` recursing?** Confirm with
   `qb::has_own_on<Derived, Base, Event>` that the derived class actually
   provides the override, and that its signature is `&&` or `const&`, never a
   non-const lvalue reference (§5).
5. **Did a scheduler abandon its coroutines?** A `CoroutineScheduler` destroys
   what it owns; one line on stderr, `WARNING: qb coroutine scheduler ...
   ABANDONED`, says it could not, and in which order it was destroyed: after its
   thread's `listener::current`, on another thread, from inside one of its own
   coroutines. A line `qb: ... was requested after that thread's event loop
   (listener::current) was destroyed` is the other end of the same lifecycle: a
   request for the loop from a static destructor (§9).
