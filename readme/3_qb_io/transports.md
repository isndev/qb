# TCP and UDP transports and sockets

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported) — 90fa721f

Transports bind the buffered stream abstractions to concrete sockets, turning a raw `tcp::socket` or `udp::socket` into a read/write/buffer unit that the asynchronous I/O layer and protocols build on.

**Prerequisites:** [qb-io overview](./README.md) · [The async runtime](./async_system.md) — **See also:** [Framing messages with protocols](./protocols.md) · [Secure (SSL/TLS) transport](./ssl_transport.md) · [QUIC transport](./quic_transport.md) · [What has no coroutine form](./gaps.md) · [The pipe](../0_foundations/buffers.md)

## The journey of one byte

Before the API surface, the path — because every rule further down this page is a step on it. A byte arrives on a connected TCP socket belonging to a session your code wrote. Here is everything that happens to it, in order:

```mermaid
sequenceDiagram
    participant K as kernel
    participant L as listener (libev)
    participant IO as io<Session> (CRTP base)
    participant T as transport::tcp
    participant P as Protocol
    participant S as Session
    K->>L: fd becomes EV_READ ready
    L->>IO: invoke() calls on(event::io const &)
    IO->>T: Derived.read()
    T->>K: recv into in_buffer.allocate_back(65536)
    T-->>IO: n bytes, free_back(65536 - n)
    loop while getMessageSize() > 0
        IO->>P: getMessageSize()
        P-->>IO: size of one complete frame
        IO->>P: onMessage(size)
        P->>S: _io.on(Protocol::message)
        IO->>T: flush(size) if should_flush()
    end
    IO->>T: eof() — reset or reorder the input buffer
    IO->>S: on(pending_read) or on(input_drained)
    IO->>T: write() if anything was published
```
<!-- src: qb/src/qb/io/async/io.h:6860-7137 (the io handler), :6367-6546 (the framing loop); qb/src/qb/io/stream.h:241-265 (read), :278-293 (flush/eof) -->

Five things are worth noticing in that picture, because each one is a rule somewhere else:

1. **The read is one call, of one bucket at most.** `istream::read()` reserves `QB_DEFAULT_READ_BUFFER_SIZE` (65 536) bytes at the tail of the input pipe -- or the room left under the read cap, when that is less (`src/qb/io/stream.h:253-254`) -- reads into it, and hands the unused tail straight back with `free_back` (`src/qb/io/stream.h:259-263`). No memmove, no realloc on the common path — that is [the pipe's cursor model](../0_foundations/buffers.md#what-allocate_back-actually-does) doing its job.
2. **The framing loop drains everything buffered before returning.** Several messages in one read are dispatched in one turn.
3. **The framework, not the protocol, removes the bytes** — `flush(size)` after `onMessage`, and only when the protocol's `should_flush()` says so.
4. **Output is drained in the same handler**, not on a separate `EV_WRITE` wake-up, whenever the read produced something to send (`src/qb/io/async/io.h:7040`). Waiting for libev to report writability instead lets the output buffer grow without bound under sustained read pressure — measured on SSL-over-UDS on macOS, where the kernel socket buffer is much smaller than TCP loopback.
5. **Nothing in that path allocates per message.** The pipes grow and are reused; the watcher registration is drawn from a freelist.

## Summary

A *transport* in `qb-io` is an adapter class that specializes the generic stream template over one concrete I/O type — a TCP socket, a UDP socket, an SSL socket, a TCP listener, or a file. It inherits the stream's input/output buffers and read/write loop, and adds whatever framing and endpoint bookkeeping that I/O type needs. The four network transports are `qb::io::transport::tcp`, `qb::io::transport::udp`, `qb::io::transport::stcp` (secure TCP), and `qb::io::transport::accept` / `saccept` (connection acceptance). Each one names the socket class it wraps, so understanding the transport means understanding two layers: the socket API underneath and the stream API on top.

This page covers the two plaintext network transports and the sockets they wrap:

- the `qb::io::socket` derivatives `tcp::socket`, `tcp::listener`, and `udp::socket`, including their connect/bind/read/write surfaces and the `qb::duration`-bounded timed variants;
- the stream classes (`istream`, `ostream`, `stream`) that every transport specializes;
- the `transport::tcp`, `transport::udp`, and `transport::accept` adapters.

SSL/TLS (`transport::stcp`) and QUIC are covered on their own pages; this page links to them where the surfaces meet.

## Concepts

### The two layers: socket, then stream

Every network transport is two layers stacked (shown for `transport::tcp`):

```mermaid
flowchart TB
    T["transport::tcp<br/>adapter — is_secure() == false"]
    S["stream&lt;tcp::socket&gt;<br/>buffers + read() / write() / publish()"]
    TS["tcp::socket<br/>connect() / read() / write() / disconnect()"]
    BS["qb::io::socket<br/>move-only RAII handle owner"]
    T -- "public inherits" --> S
    S -- "owns _in" --> TS
    TS -- "protected base" --> BS
```

The lower layer is a thin, move-only wrapper over a native socket handle. The upper layer adds a pair of growable buffers (`qb::allocator::pipe<char>`) and the read/write loop that the event loop and protocols drive. The transport adapter itself is usually a few lines — it picks the socket type and sets compile-time flags such as `is_secure()`.

`qb::io::socket` and the typed sockets are **move-only**: copy construction and copy assignment are deleted, and the destructor closes the handle. Pass them by value to transfer ownership (for example, moving an accepted socket from a listener into a session), never by copy.

### Peer IPs and socket ownership

A server-associated TCP session's `ip() const` returns `std::string` by value. Its normal TCP/TLS transport
uses `socket::peer_ip()`: the first successful IP lookup is formatted and retained by the socket, so repeated
reads reuse it. A transport that does not provide a compatible `peer_ip()` keeps the existing
`peer_endpoint().ip()` fallback. `port()` and `peer_endpoint()` still perform their ordinary queries.
<!-- src: qb/src/qb/io/async/tcp/client.h:239-253 (ip and port), qb/src/qb/io/system/sys__socket.cpp:1445-1463 (peer_ip and invalidate_peer_ip) -->

The cache is empty until an IP is successfully requested. An unconnected socket or a non-IP peer returns
an empty string without allocating or remembering a cache entry, so a failed lookup before connection
cannot poison a later connection. A returned string may itself allocate; this is not a promise of
allocation-free IP access. The cache follows the descriptor through moves and swaps. Closing or releasing
the socket clears it, as do the low-level socket's member connection/disconnection attempts, even when an
attempt fails. Adopting a generic `io::socket` into a TCP socket closes the old destination before
transferring the incoming descriptor and its cache; a fresh raw-handle adoption starts uncached.
<!-- src: qb/src/qb/io/system/sys__socket.cpp:766-772 (swap), :874-878 (release_handle), :1000-1002 (connect), :1027-1034 (timed connect_n), :1093-1106,1125-1129 (connect_n and disconnect), :1444-1463 (peer_ip), :1543-1550 (close); qb/src/qb/io/tcp/socket.cpp:61-70 (generic socket adoption) -->

The wrapper cannot observe a peer changed through a raw descriptor or a static socket helper. After
such an operation, call `invalidate_peer_ip()` on the owning socket before reading its IP again. Keep
these accesses on the owning thread. A released raw handle loses the cache; a fresh wrapper starts a new
ownership period. The added cache changes the socket layout, so rebuild consumers according to the
[binary compatibility policy](../../VERSIONING.md#binary-compatibility); its size depends on the target's
layout and alignment, not just the size of a pointer.
<!-- src: qb/src/qb/io/system/sys__socket.h:1316-1327 (peer_ip and invalidate_peer_ip) -->

### The CRTP sandwich, and the one rule the type system does not enforce

A working session is three independent pieces glued by CRTP, and knowing which piece owns what is what makes the next rule make sense.

```mermaid
flowchart TB
    D["your Session : public use&lt;Session&gt;::tcp::client&lt;Server&gt;<br/>owns: on(Protocol::message), on(event::disconnected), your state"]
    C["async::tcp::client&lt;Session, transport::tcp, Server&gt;<br/>base list: io&lt;Session&gt; FIRST, then transport::tcp"]
    I["io&lt;Session&gt; : base&lt;io&lt;Session&gt;, event::io&gt;<br/>owns: the libev watcher, the framing loop, dispose()"]
    T["transport::tcp = stream&lt;tcp::socket&gt;<br/>owns: the fd, the two pipe&lt;char&gt; buffers"]
    P["Protocol : AProtocol&lt;Session&gt;<br/>owns: getMessageSize / onMessage — held by io&lt;&gt;, not by the transport"]
    D --> C
    C --> I
    C --> T
    I -. "drives" .-> P
    P -. "reads _io.in(), writes _io.on(message)" .-> D
```
<!-- src: qb/src/qb/io/async/tcp/client.h:122-132 (the base list), qb/src/qb/io/async/io.h:4691 (io), :4831-4832 (the protocol members), qb/src/qb/io/transport/tcp.h:42 (the transport) -->

**Base destruction order is the reverse of the base list — so the transport, which owns the fd, is destroyed *before* the `io<Derived>` base, which owns the watcher.** Leave the watcher armed until the `io<Derived>` destructor and libev's `ev_io_stop` runs against an already-closed descriptor, corrupting its per-fd bookkeeping (`anfds[fd]`). That is an intermittent use-after-close whose symptom is a later crash somewhere else entirely, in `clear_pending` or `fd_change`.

The fix is the same in every composition, and it is a **destructor body**, because a destructor body runs before any base destructor — i.e. while the transport is still alive and the fd is still valid:

```cpp
~client() {
    this->_async_event.stop();
}
```
<!-- src: qb/src/qb/io/async/tcp/client.h:328-330 -->

Every combination in the tree carries it, each with the reasoning written next to it: `tcp::client` in both its server-associated and standalone forms (`src/qb/io/async/tcp/client.h:183-185`, `:328-330`), `udp::server` (`src/qb/io/async/udp/server.h:94-96`), and the acceptor, whose `_Prot` base owns the *listening* socket and whose destructor stops `_async_event` for the same reason (`src/qb/io/async/tcp/acceptor.h:184-186`). Stopping an already-stopped or never-started watcher is a no-op, so the call is unconditional.

**If you write your own composition of an `async::io`/`input`/`output` base with a transport, you owe it that destructor.** Nothing in the type system asks for it. Server-associated sessions are the most exposed case: one destroyed while still connected — its server torn down under it — has had no `dispose()` to stop its watcher, so without the destructor the watcher outlives its fd. (`dispose()` itself stops a session's watcher since 3.4, `src/qb/io/async/io.h:7287-7323`: through 3.3 it did not — the server owns that lifecycle — and a disposed session that something still held was dispatched on every loop pass, Huly QB-1270.)

A second rule with no compiler behind it, from the same sandwich: **the protocol belongs to the `io<Derived>` base, not to the transport.** `switch_protocol<P>(args...)` constructs `P`, checks `ok()`, takes ownership into the component's protocol list and makes it active (`src/qb/io/async/io.h:5419`); `clear_protocols()` ends them all and leaves the never-null `NoProtocol` sentinel behind (`src/qb/io/async/io.h:4831`) -- before it returns, or, called from the read loop's dispatch or under a `protocol_pass()`, once the outermost of those has returned (since 3.4, Huly QB-1278). A protocol that outlives its session, or one cleared mid-message, is a lifetime question about that list — see [Protocols](./protocols.md#using-a-protocol-in-an-io-component).

A third, for a client that is ITSELF the io of every connection it opens — it reconnects rather than building a new io per connection, as qbm-http's HTTP/2 client, qbm-pgsql's `Database` and qbm-redis's clients do: **reuse the object only once the previous connection's teardown has run, and clear what it left.**
`disconnect()` defers `dispose()` to the watcher's next dispatch, so a `start()` or a `reset_io_state()` issued before it cancels the teardown and the disconnection is lost. Both refuse it in a debug build — `reset_io_state()` (`src/qb/io/async/io.h:7365-7376`)
and `start()`, which also refuses a restart from inside `on(event::disconnected&&)` (on a standalone client `dispose()` undoes it as soon as that handler returns), and which arms writing at once when data is already waiting in `out()` (`pendingWrite()`, which `start_events()` reads), so what was published before it leaves as if published right after it (`src/qb/io/async/io.h:5542-5594`, `:5086-5095`).
A standalone client that must have failed its requests when its own disconnect returns calls the protected `disconnect_now()`: the teardown runs on the spot, without a loop pass, or — from inside a protocol handler, where the dispatch is on the stack — as soon as that handler returns (`src/qb/io/async/io.h:6340-6348`).
On a stream transport `dispose()` and `start()` never touch the buffers: `reset_for_reconnect()` clears both, and the protocols, before the next transport is installed (`src/qb/io/async/io.h:7403-7415`) — what the previous connection left in `out()` would otherwise be the first bytes of the next one (Huly QB-202). Never from a protocol's handler: the dispatch that called it still flushes the message off `in()` once the handler has returned (`src/qb/io/async/io.h:7394-7395`).
What is appended to the RAW `out()` asks nothing of the loop -- `publish()` and `*this << x` watch writability themselves. Built by the handler of a message, a raw build is written by the write half of that dispatch, which watches writability for what the socket did not take of it -- as for anything a write pass leaves queued (since 3.4, Huly QB-1284: after a partial send the rest waited for the connection's next read, for ever from a peer that reads its answer first). Anywhere else -- a timer, another object's handler -- call `ready_to_write()` after it.
The transport is another matter: a standalone object's `dispose()` ends the one its connection ended with, once the watcher is stopped and `on(event::disconnected&&)` has returned, through `detail::end_transport` (`src/qb/io/async/io.h:7329-7333`). When the peer's EOF or a socket error ended the connection it is closed, and a client whose peer hung up keeps no CLOSE_WAIT socket. When the object ended it — `disconnect()`, a framing error, a TLS error it found, in the handshake or after it (Huly QB-1414, QB-1426), the end of `close_after_deliver()` — the descriptor **leaves the object for its thread's loop** (`detail::close_after_peer`, `src/qb/io/async/lingering_close.h:63`), which shuts the sending side down — the peer reads EOF once everything queued has left, and nothing is reset — reads and drops what the peer still sends, and closes the descriptor on the first of: the peer's EOF, a socket error, `linger()` (2 s by default, `set_linger()`; `input<>` and `output<>` carry no bound of their own: 2 s) or about 16 MiB dropped (`src/qb/io/async/teardown.h:434-488`). A close at once would reset a peer whose bytes are still unread: its next send fails, and on Windows it also drops what it received and has not read yet. From `dispose()` on, `transport().is_open()` is false — `on(event::dispose&&)` reads no peer from it: read the peer in `on(event::disconnected&&)` — so the object is destroyed, or connected again, at once, and nothing it holds names a descriptor it gave away (a TLS socket detaches its `SSL` object from it, `src/qb/io/tcp/ssl/socket.cpp:1440-1447`). One of the io's own size guards (`message_too_large`, `buffer_overflow`) and a `linger()` of zero close at once (`src/qb/io/async/teardown.h:272-278`); an acceptor keeps its listening socket, a datagram object its socket, and an object destroyed while still connected closes at once, as before. In 3.3 the half-closed descriptor stayed in the object until its destruction or its next transport: a peer that kept writing blocked for ever, and that later close could reset away what the object had just sent (Huly QB-1270); before 3.3 the transport was left as it was (Huly QB-1060). The next connection comes with its own transport, installed once `dispose()` has returned — one installed from inside `on(event::disconnected&&)` is the one ended.

**What the loop holds, and what it costs.** A socket the loop is closing after its peer is a read watcher and a timer of that thread's loop. A program that blocks in `qb::io::async::run()` until its loop is empty therefore returns when its last closing socket is gone: at once when the peer closes on the EOF or `linger()` is zero, `linger()` later against a peer that stays silent. An engine never waits: its cores stop, and their sockets close with them. The bound runs on the loop: a thread that stops running its loop keeps the descriptor until the loop runs a pass, is cleared (`listener::clear()`) or the thread ends. Two limits a program cannot set bound what a loop holds: at most 64 closing sockets — one more closes one at once, the oldest that ended by a TLS alert, else the oldest (Huly QB-1426; `src/qb/io/async/lingering_close.cpp:46`) — and 16 MiB read per socket, what a peer may have had on its way when it reads the EOF (`src/qb/io/async/lingering_close.cpp:58`); and when the system refuses a descriptor to a TCP connect or an `accept()` (`EMFILE`, `ENFILE`), the thread's closing sockets are closed at once, oldest first, and the call is made again (`src/qb/io/tcp/socket.cpp:54-58,74-76`, `src/qb/io/tcp/listener.cpp:122-128`) — an `accept()` only where the refused connection is still in the backlog: macOS has closed it by then, so there the failure is returned as it came and the next connection finds the descriptors. To let a peer that is STILL SENDING read your last bytes — an upload answered early, a request refused — a server session calls `close_after_deliver()`, whose wait is bounded in time alone; `disconnect()` is the abort, and a peer that goes on sending into it past those 16 MiB is reset.

**A TLS connection is told that it ends (3.4, Huly QB-1270).** TLS has its own end of stream — the `close_notify` alert — and a peer that reads the FIN without it cannot tell a stream its sender ended from one something cut: OpenSSL 3 reports an error (`SSL_R_UNEXPECTED_EOF_WHILE_READING`), and a body the end of the connection delimits is ambiguous. Every close this side makes of a connection whose output it has written sends one alert before the FIN, and never waits for the peer's (`src/qb/io/async/teardown.h:291-292`). A standalone object's `dispose()` writes it while the transport still owns the descriptor, then hands the descriptor to the loop — or closes it at once, with a `linger()` of zero or after a size guard (`src/qb/io/async/teardown.h:463-469`); so does a session whose `disconnect()` found nothing left to write. A session's lingering `close_after_deliver()` writes it after the delivered bytes and before the half-close (`detail::shutdown_send`, `src/qb/io/async/teardown.h:360-364`, from `src/qb/io/async/io.h:4902`), and the peer's own alert then ends that linger as its EOF does; output published to the session after that cannot be sent — its stream is ended — so the write fails and the session is released at once, as before. A session that closes at once — a `linger()` of zero, a size guard — and a stream destroyed while still connected with nothing left to write send it from `ssl::socket::disconnect()` (`src/qb/io/tcp/ssl/socket.cpp:1418-1422`): the bound decides how long the peer is waited for, not whether the stream is ended properly. Such a close is still a close with whatever the peer sent unread — a reset (above) —, and right after its handshake a TLS 1.3 client has its server's session tickets unread until a dispatch reads them. A client that wants its FIN avoids each such close: against a `linger()` of zero it keeps a non-zero one, or reads once first — a first message from its server; a size guard closes at once whatever the linger (`close_bound()`) — after `buffer_overflow`, a write, it reads once first; after `message_too_large` the rest of the oversized message is unread, and that close resets whatever the client does; and it is not destroyed while connected: it calls `disconnect()` and lets the loop run a pass, which hands the descriptor to the loop, before the object dies (see [SSL/TLS transport](./ssl_transport.md)). A peer that ended the TLS session first — its own `close_notify` was read — is answered with this side's before the close (RFC 8446 6.1; see [SSL/TLS transport](./ssl_transport.md)). **None is sent** before the handshake completed, after a fatal TLS error — a peer's bare EOF is one for OpenSSL 3 —, after a reset — the socket records its end when it reads or writes one, and nothing more is written into that connection — or when the object still has output queued, whoever ended the connection: that output is dropped, the stream is cut, and an alert would tell the peer that a truncated message is whole (`detail::end_cut_stream`, `src/qb/io/async/teardown.h:328-333`; the `complete` argument of `end_transport`, `src/qb/io/async/io.h:7331-7333`). `pendingWrite()` is read before `on(event::disconnected&&)` runs (`src/qb/io/async/io.h:7251`) and again after it: a hook that empties the queue — what a reconnecting client does with the bytes of a dead connection — drops that output all the same, and one that queues more has cut the stream too. A stream closed or destroyed with output still queued, and never disposed — a client destroyed while connected, a server destroyed with its sessions, `stream::close()` — is cut the same way: `stream<>` and `ostream<>` end the TLS session quietly before they drop what they hold (`src/qb/io/stream.h:473-478`, `:672-677`); and a session that is extracted (`io_handler::extractSession()`) with output queued — before its `on(event::extracted&&)` or after it — leaves a stream marked cut: it goes on under its next owner, whose close says nothing (`src/qb/io/async/io_handler.h:244-253`). The stream is judged before the hook runs (`src/qb/io/async/io.h:7253`): a hook that closes the transport itself finds it already ended without a word. What the object cannot know is what you still meant to send: to abandon a message half-way, call `transport().quiet_shutdown()` before `disconnect()`. The alert is one write on a non-blocking socket: one that cannot take it is closed without it. After it the loop reads the descriptor raw, as for any connection: what the peer answers — its own `close_notify`, late records — is dropped as bytes, and its EOF ends the close at once. A session saved with `get_session()` resumes after either side closed (see [SSL/TLS transport](./ssl_transport.md)). Kernel TLS is not enabled by qb (`SSL_OP_ENABLE_KTLS` is never set). A context of yours that enables it moves the record layer into the descriptor: OpenSSL would still send the alert, but the loop would read that descriptor through the kernel's TLS instead of raw, and what it reads there — and how the peer's alert shows — is not what this close was built and measured on. Close such a connection at once: `set_linger(qb::duration::zero())`.

### A client that keeps its connection: the reconnect contract (`qb/io/reconnect.h`)

A client that keeps one connection open -- and reopens it when it is lost -- has the same questions to answer
whatever it speaks: where does it stand, why did it stop, what did a stream lose, how long does it wait before trying
again. `qb/io/reconnect.h` gives those answers one vocabulary (Huly QB-126), names and pure functions only, nothing to
link. qb-io runs no such client itself; the modules do: the qbm-redis client and consumers, the qbm-pgsql connection,
and the qbm-http clients, whose retry policy is this header's `reconnect_policy` under another name (as qbm-redis's
is).

- **`qb::io::connection_state`** -- what a client's `state()` answers: `idle`, `connecting`, `handshaking`, `ready`,
  `reconnecting`, `down`. A client is usable only in `ready`: the handshake -- the protocol's, the user's hook, the
  replay of its session -- has run on that connection before any byte of the user's. `down` is the only terminal
  state, and only an explicit `connect()` leaves it.
- **`qb::io::down_reason`** -- why it is down: `user` (`disconnect()`, terminal whatever the policy), `peer` and
  `protocol` (a loss with no reconnection run armed), `retries_exhausted` (a run spent its attempts),
  `handshake_refused` (the server or the hook refused; no run retries it). Shaped like the death watch's
  `qb::DownReason`.
- **`qb::io::gap_reason` and `qb::io::gap_info`** -- what a stream lost at one point: a reconnection, or an overflow
  of the client's own queue, and how many items the client dropped. A stream says so in band, with one marker before
  the first item after the hole.
- **`qb::io::reconnect_policy`** -- the backoff of a run: `max_attempts` (-1 = unlimited), `initial_delay` (100 ms),
  `max_delay` (30 s), `multiplier` (2.0), `jitter` (a quarter either way), `connect_timeout` (zero = the client's
  own), `on_retry`; `next_delay(attempt, rng)` and `allows_attempt(attempts)` are pure, so a policy is tested on its
  own. Growth is evaluated in integer milliseconds and stops when the next step equals the current
  delay, including zero or a fractional multiplier truncated back to the same millisecond. Jitter is
  applied once afterwards; a zero wait remains zero, and a jittered wait saturates at the largest
  whole millisecond representable by `qb::duration`. It is not `qb::io::async::retry_policy`, which
  retries a coroutine body on an exception.

What the clients promise, in short: an explicit disconnect is terminal and only a peer's loss starts a run; a refused
handshake is terminal and a transport failure during one is one more attempt; in-flight work fails once, with the
reason; nothing waits for ever. What becomes of work submitted outside `ready` is each client's documented policy:
qbm-redis holds it until the client is ready, up to its command timeout; qbm-pgsql refuses it.

<!-- src: qb/src/qb/io/reconnect.h:63-80 (connection_state), :117-133 (down_reason), :167-173 (gap_reason), :201-204 (gap_info), :218-321 (reconnect_policy) -->

### Stream abstractions

The three stream templates live in `qb/io/stream.h`. Each is parameterized by the underlying I/O type `_IO_`:

- **`qb::io::istream<_IO_>`** — owns the I/O object (`_in`) plus an input buffer. `read()` pulls bytes from the transport into the buffer; `flush(size)` drops `size` consumed bytes from the front; `pendingRead()` reports buffered bytes.
- **`qb::io::ostream<_IO_>`** — owns its own I/O object (`_out`) plus an output buffer, for output-only streams. `publish(data, size)` copies bytes into the buffer -- its own too: `data` may point into `out()` (3.4) --; `write()` drains the buffer to the transport.
- **`qb::io::stream<_IO_>`** — combines both for bidirectional channels, reusing the single `_in` I/O object inherited from `istream` for both directions (the usual socket case). This is the base for `transport::tcp`, `transport::udp`, and `transport::stcp`.

`stream::write()` calls `this->_in.write(...)`, so a bidirectional stream sends through the same socket it reads from. Reading and writing both go through buffers, so partial reads and partial writes are handled by the stream, not by your code.

Buffer growth is bounded for denial-of-service protection. `set_max_read_buffer_size(size)` and `set_max_write_buffer_size(size)` adjust the per-stream caps at runtime; the defaults are `QB_MAX_READ_BUFFER_SIZE` and `QB_MAX_WRITE_BUFFER_SIZE` (200 MiB each, defined in `qb/io/config.h`). The per-read chunk size is `QB_DEFAULT_READ_BUFFER_SIZE` (65536 bytes). Passing `SIZE_MAX` to either setter disables the cap; that is not recommended for network-facing components. A TCP session -- `qb::io::async::tcp::client`, what `use<S>::tcp::client` and its TLS form build on -- holds its transport as a private base and re-exposes `max_write_buffer_size()` and `set_max_write_buffer_size()` with `in()` and `out()`, so a session reads and sets its own write cap, and a protocol over it reads the cap it really has (Huly QB-86: a session could reach neither). It re-exposes `max_read_buffer_size()` and `set_max_read_buffer_size()` beside them (since 3.4, Huly QB-86): a session bounds what a peer makes it buffer as it bounds what it queues for one. They come from its transport: one of yours that is not built on `qb::io::stream` may lack them, and `publish()` then reads the `max_write_buffer_size()` it has, or the one your session declares.

The cap is enforced at two different layers, and they behave differently, so it is worth knowing which one you are calling:

| Layer | Call | On overflow |
|---|---|---|
| stream | `istream::read()` | with no room left under the cap, returns `qb::io::ErrBufferLimitExceeded` (`-2`) without reading (`src/qb/io/stream.h:249-251`) |
| stream | `stream::publish(data, size)` | returns `nullptr` and copies nothing (`src/qb/io/stream.h:637-647`) |
| CRTP | `io<Derived>::publish(args...)`, i.e. `*this << x` | **disconnects the session** with `disconnect_reason::buffer_overflow` (`src/qb/io/async/io.h:4724-4728`) |

The CRTP layer checks twice, before and after streaming the arguments in, and on the second check it retracts the overflowing tail with `free_back` before disconnecting, so the buffer never actually exceeds its cap (`src/qb/io/async/io.h:4736-4748`). The read-side `-2` is likewise turned into a disconnect one level up, at `reason == -3` (`src/qb/io/async/io.h:6971-6974`). So from a session's point of view every buffer-cap breach ends the connection; the `nullptr`/`-2` returns are what the layer below reports upward. A UDP object reaches the same end by another road: `transport::udp` refuses the append its queue has no room for -- the WHOLE datagram it belonged to, never one cut short --, and the object's `publish()` reads that answer and disconnects with `buffer_overflow` (the UDP transport, below), as it does for the record a `publish()` with no operand would begin past the cap; a datagram past `MaxDatagramSize` is refused whole, and the object goes on.

Under its cap, a buffer still asks the system for memory, and the system may refuse it. On a stream transport the connection that asked pays for it, alone (since 3.4, Huly QB-1284: these calls are `noexcept`, and the refusal ended the process):

| Call | On memory refused |
|---|---|
| `istream::read()`, `transport::stcp::read()` | `-1`, the last error `ENOMEM` (`WSAENOBUFS` on Windows), nothing read. An `io<>` or an `input<>` ends with that error in `event::disconnected::error_code`; the others go on, one that grows in the same pass of the loop included |
| the input of a QUIC stream session | the session ends with that error in `event::disconnected::error_code`, its stream reset, every octet given back to the peer's credit; the connection and its other streams go on (Huly QB-1397) |
| `stream::publish(data, size)` | `nullptr`, the same last error, the queue as it was. The caller decides, as at the cap |
| `publish(args...)`, `*this << x` | throws `std::bad_alloc`, as `<<` into a pipe does. A handler that lets it out ends its session, `handler_error` |
| `transport::udp::read()` | `ErrDatagramDropped`, the same last error: that datagram is dropped and counted (`dropped_reads()`), the object goes on |
| `transport::udp::publish_to(to, data, size)` | `nullptr`, the same last error, the queue as it was |
| `bind()`, `listen()`, `connect()`, `n_connect()` by a URI, a host or a path | `-1`, the same last error |
| `pipe<char>::put(data, size)` and `write(data, size)`, the `push` of an event | the process ends: they answer nothing and throw nothing |

The read cap is exact, and that is recent. A read asks for the bucket or the room left under the cap, whichever is smaller (`src/qb/io/stream.h:253-254`), so the input buffer fills to the cap and never past it, and the read is refused only when the buffer already holds the cap -- or more, when a cap is set under what is buffered. Until 3.4 a read was a whole bucket or nothing: a cap below 64 KiB refused every read, and a stream whose buffered input came within a bucket of its cap was refused although the octets waiting fit (Huly QB-86). A cap is therefore sized to the largest message the protocol frames, not to a multiple of the bucket. What a read has no room for stays where it was -- in the socket, or, over TLS, [inside the session](./ssl_transport.md#the-stcp-transport) -- and is read once the protocol has consumed and the buffer has room. A buffer at its cap is refused at the next read whatever brings that read: more octets, or the peer's end of stream, which then ends the session as an overflow rather than as a close by the peer. And a cap of 0 refuses every read: a session that sets it reads nothing more, and its lingering close, which could drain nothing, ends at the first octet its peer still sends.

<!-- src: qb/src/qb/io/stream.h:104 (ErrBufferLimitExceeded), :218 (set_max_read_buffer_size), :617 (set_max_write_buffer_size), qb/src/qb/io/async/tcp/client.h:94,97 (the session's re-exports of the write cap), :93,96 (of the read cap) -->

### TCP socket: `qb::io::tcp::socket`

`qb::io::tcp::socket` (`qb/io/tcp/socket.h`) provides reliable, ordered, byte-stream communication over IPv4, IPv6, or — when `QB_ENABLE_UDS` is active — Unix domain stream sockets. It inherits `protected` from `qb::io::socket` and re-exports the handle accessors (`is_open`, `native_handle`, `close`, `local_endpoint`, `peer_endpoint`, `set_nonblocking`, `release_handle`, and the option getters/setters) through `using`-declarations.

Lifecycle and addressing:

| Method | Returns | Purpose |
|---|---|---|
| `init(int af = AF_INET)` | `int` (0 on success) | Open the socket with `SOCK_STREAM` for the given address family. |
| `bind(endpoint const&)` / `bind(uri const&)` | `int` | Bind to a local endpoint or URI. |
| `connect(endpoint const&)` | `int` | Blocking connect to a remote endpoint. |
| `connect(endpoint const&, qb::duration wtimeout)` | `int` | Connect with a time bound on the TCP handshake, measured on the monotonic clock. |
| `connect(std::vector<endpoint> const&)` / `connect(std::vector<endpoint> const&, qb::duration)` | `int` | Since 3.3: connect to the first address of the list that answers; a refused or unrouted one is closed and the next is tried, the timed form giving each attempt `tcp::connect_attempt_budget(time left, addresses left)`. `-1` for an empty list. |
| `connect(uri const&)` / `connect(uri const&, qb::duration)` | `int` | Connect (optionally timed) to a URI; a host name is tried at every address of the URI's family, in order (3.3). |
| `connect_v4(host, port)` / `connect_v6(host, port)` / `connect_un(std::filesystem::path const&)` | `int` | Blocking connect to a v4/v6/Unix target; `connect_v4` / `connect_v6` try every address of the host, in order (3.3). |
| `n_connect(endpoint const&)` / `n_connect(uri const&)` | `int` | Begin a non-blocking connect: `0` when it is made at once, else `-1` and the error says which. `qb::io::socket::connect_in_progress(error)` is true for one under way, whose end the socket's writability tells; any other error is a refusal -- on Linux `EAGAIN` is one, from a Unix socket whose server's backlog is full (3.4). |
| `n_connect_v4` / `n_connect_v6` / `n_connect_un(std::filesystem::path const&)` | `int` | Non-blocking connect to a v4/v6/Unix target. |
| `connected()` | `void` | No-op finalizer for a non-blocking connect; overridden by `ssl::socket` to drive the handshake. |
| `disconnect()` | `int` | Shut down both directions and close the handle. |

Data transfer:

| Method | Returns | Notes |
|---|---|---|
| `read(void* dest, std::size_t len)` | `int` | Positive = bytes read. `-1` with system error 0 means graceful peer close; `-1` with a nonzero error also covers failure or `EWOULDBLOCK`/`EAGAIN`. |
| `write(const void* data, std::size_t size)` | `int` | Bytes written; may be less than `size` if the send buffer is full; negative means error. |

A return of `0` from `connect`-family calls is success; `qb::io::SocketStatus::Done` is the enumerator with value `0`, so comparing `connect_v4(...) == qb::io::SocketStatus::Done` is equivalent to comparing against `0`.

The Unix-domain-socket entry points (`connect_un`, `n_connect_un`, and `tcp::listener::listen_un` / `udp::socket::bind_un`, and the `ssl::socket` mirrors) take a `std::filesystem::path`, so a `std::filesystem::path`, a `std::string`, or a string literal all bind without an explicit conversion. The path and its NUL have to fit `sun_path` -- 107 octets at most on Linux and Windows, 103 on macOS and the BSDs --: a longer one names no address (`endpoint::path_too_long()`), and every call given it answers `-1` with `ENAMETOOLONG`, `WSAENAMETOOLONG` on Windows (`qb::io::socket_error_name_too_long`; since 3.4, it was cut). Windows has the stream sockets (`listen_un` works there since 3.4) and no datagram one: `bind_un` answers `EAFNOSUPPORT`. On every system a server leaves its file when it closes, and the next `listen_un` on that path answers `EADDRINUSE` until the program removes it. A `unix://` URI has no place for a drive letter: on Windows it names a path of the current drive, where the path forms take any.

The timed `connect(endpoint, qb::duration)` overload performs a non-blocking connect and waits up to `wtimeout` for completion. Non-positive durations are clamped to zero, meaning a single poll. A refusal ends the wait: at once on POSIX, after about two seconds on Windows, whose TCP sends its SYN again (before 3.4 it told a timeout there, at the end of the whole time). A connect that reaches the socket itself -- a client given, as its local port, the port of the dead server it tries -- is refused, `ECONNREFUSED` (3.4; over IPv4 macOS refuses it itself, `EINVAL`); `qb::io::async::tcp::connect()` and `starttls_connect()` refuse it too, and try the next address. On expiry the call fails and the underlying error is read through the static base accessor `qb::io::socket::get_last_errno()` (it is not re-exported as a typed-socket member). Every timed call -- this one, `send_n`, `recv_n`, `handle_read_ready`, `handle_write_ready`, `udp::socket::read_timeout` -- takes any descriptor: past `FD_SETSIZE` on POSIX, where 3.3 answered `EINVAL`, it waits with `poll()`, in whole milliseconds rounded up.

Only a descriptor the `connect` over a list opens itself is replaced between two attempts: a socket already open before the call -- its descriptor may carry options -- gets the first address only (`src/qb/io/tcp/socket.cpp:174-187`). A connect to one address, `connect(endpoint)`, its timed form or `n_connect(endpoint)`, answers by the same rule when it fails: it closes the descriptor it opened itself, so that `is_open()` is false, and the last error is the connect's (since 3.4, Huly QB-1424; 3.3 left it open); it keeps one that was open before the call, and that of a connect under way. The by-name connects build their list with `qb::io::tcp::resolve_endpoints(af, host, port)`, every address of the family in the resolver's order (`src/qb/io/tcp/socket.cpp:109-138`); resolve on the [offload pool](./coroutines.md#offloading-blocking-work) and pass the list yourself when the lookup must stay off the loop.

<!-- src: qb/src/qb/io/tcp/socket.h -->

### TCP listener: `qb::io::tcp::listener`

`qb::io::tcp::listener` (`qb/io/tcp/listener.h`) accepts incoming TCP connections. It inherits `private` from `qb::io::socket` and exposes the same handle accessors as `tcp::socket`.

| Method | Returns | Purpose |
|---|---|---|
| `listen(endpoint const&, listen_options const& = {})` / `listen(uri const&, listen_options const& = {})` | `int` | Open, bind, and listen on an endpoint or URI; backlog is `SOMAXCONN`. |
| `listen_v4(port, host = "0.0.0.0", listen_options const& = {})` | `int` | Listen on an IPv4 address. |
| `listen_v6(port, host = "::", listen_options const& = {})` | `int` | Listen on an IPv6 address. |
| `listen_un(std::filesystem::path const&)` | `int` | Listen on a Unix domain socket (requires `QB_ENABLE_UDS`). |
| `accept()` | `tcp::socket` | Accept one connection and return it as a new socket; the result is not open on error. |
| `accept(tcp::socket& sock)` | `int` | Accept into an existing socket object; `0` on success. |
| `disconnect()` | `int` | Shut the listening socket down -- on Linux, stopping it accepting; macOS refuses a listener's shutdown (`ENOTCONN`) and it accepts on --; it stays open (`close()` closes it). |

Closing a listener shuts its socket down first, as in 3.3.0 (`close()`, its destruction, `disconnect()`): on Linux that wakes a thread blocked in `accept()`, and stops the socket listening for every holder of a shared descriptor -- `dup()`, `fork()`, SCM_RIGHTS, a socket-activation manager (read; Huly QB-1284). `close(QB_SD_NONE)` closes it without the shutdown, leaving it to its other holders. macOS and the BSDs refuse a listener's shutdown (`ENOTCONN`, measured): there the listener accepts on until it is closed.

A blocking listener blocks in `accept()`; a non-blocking listener (`set_nonblocking(true)`) returns an error such as `EWOULDBLOCK` when no connection is queued, and is typically driven by the event loop.

The server-side bind sets a platform-correct address-reuse option. On POSIX it sets `SO_REUSEADDR`, so a restarted listener can rebind its port immediately while old connections linger in `TIME_WAIT`. On Windows it instead sets `SO_EXCLUSIVEADDRUSE`: binding a port already in active use fails fast with `WSAEADDRINUSE`, and no other process can hijack (silently shadow) the port — Windows already allows rebinding `TIME_WAIT` ports with no option set, and its `SO_REUSEADDR` has hijack semantics that would let a second bind succeed yet never accept.

**Sharing a port, by name (3.3).** `listen_options{.reuse_port = true}` sets `SO_REUSEPORT` between the socket's creation and its bind (`src/qb/io/tcp/listener.h:32-46`). Every listener that asks shares the port; one that did not ask is refused it, so two unrelated servers still never share one by accident. On Linux the kernel balances incoming connections across the listeners that share the port -- one listener per `VirtualCore`, each accepting and serving its own connections, with no acceptor handing sockets to another core. macOS and the BSDs share the bind without balancing. Windows has no such option, and a listen that asks for it fails with `ENOPROTOOPT` rather than binding a port nobody else may take (`src/qb/io/system/sys__socket.cpp:542-549`). The low-level twin is `socket::reuse_port(bool)`; `socket::reuse_address(bool)` sets `SO_REUSEADDR` only since 3.3 -- it set `SO_REUSEPORT` too, sharing the port of whoever called it without saying so (`src/qb/io/system/sys__socket.h:1342-1358`). A complete run is `examples/05-services/05-sharded-accept`: four cores, one port, the distribution measured.

<!-- src: qb/src/qb/io/tcp/listener.h -->

### UDP socket: `qb::io::udp::socket`

`qb::io::udp::socket` (`qb/io/udp/socket.h`) provides connectionless, datagram (message-oriented) communication over IPv4, IPv6, or datagram Unix domain sockets. It inherits `private` from `qb::io::socket` and re-exports the same handle accessors as `tcp::socket`. Note that `init()` here returns `bool` (`true` on success), unlike the TCP socket's `int`.

Three datagram-size constants matter:

- `DefaultDatagramSize` = `512` — a conservative size for an application that sizes its own datagrams: one this small crosses any path unfragmented. qb itself reads and sends larger ones.
- `MaxDatagramSize` = `65507` — the largest IPv4 UDP payload, and the largest datagram the UDP transport sends: every family takes it. That is what the transport QUEUES. On macOS a socket sends no datagram longer than its send buffer -- 9216 octets as the system gives it over IPv4 and IPv6, 2048 over AF_UNIX (measured, macOS 27): a longer one is taken by `publish()`, refused at the send (`EMSGSIZE`), dropped and counted in `dropped_writes()`, and the object goes on. `set_buffer_size(n)` raises that bound to n (since 3.4 the bound is written, Huly QB-1284).
- `MaxReceivedDatagramSize` = `65527` — the largest UDP payload, an IPv6 datagram's, and the largest a read takes. Since 3.4 (Huly QB-1284): a read took 65507, so an IPv6 datagram past them was truncated on Linux and macOS and refused on Windows.

Binding and lifecycle:

| Method | Returns | Purpose |
|---|---|---|
| `init(int af = AF_INET)` | `bool` | Open the socket with `SOCK_DGRAM`. |
| `bind(endpoint const&)` / `bind(uri const&)` | `int` | Bind to a local endpoint or URI. |
| `bind_v4(port, host = "0.0.0.0")` / `bind_v6(port, host = "::")` / `bind_un(std::filesystem::path const&)` | `int` | Bind to a v4/v6/Unix local address. |
| `address_family()` | `int` | Report the socket's address family. |
| `is_bound()` | `bool` | Whether the socket is bound to a local address. |
| `disconnect()` | `int` | Clear any default destination and close the socket. |

Datagram I/O — each datagram carries its own peer, so reads return the sender and writes name the destination:

| Method | Returns | Notes |
|---|---|---|
| `read(void* dest, std::size_t len, endpoint& peer)` | `int` | Read one datagram; `peer` is filled with the source. Negative on error. |
| `read_timeout(void* dest, std::size_t len, endpoint& peer, qb::duration const& timeout)` | `int` | Read one datagram, waiting up to `timeout`. Negative on error or timeout, or when the system refuses to make the socket non-blocking. |
| `try_read(void* dest, std::size_t len, endpoint& peer)` | `int` | Non-blocking attempt: bytes read, `0` for an empty datagram; `-1` if none is there, the last error a would-block (`socket::not_recv_error()`), and on any other error. Toggles non-blocking around the call and restores the prior state. |
| `write(const void* data, std::size_t len, endpoint const& to)` | `int` | Send one datagram to `to`. Usually returns `len` on success; negative on error. |

Socket options for broadcast and multicast:

| Method | Purpose |
|---|---|
| `set_buffer_size(size)` | Set `SO_SNDBUF` and `SO_RCVBUF`. On macOS the send buffer is also the largest datagram the socket sends (9216 octets by default over IP, 2048 over AF_UNIX): give it the largest datagram the application sends. |
| `set_broadcast(bool)` | Toggle `SO_BROADCAST`. |
| `join_multicast_group(group, iface = "")` / `leave_multicast_group(...)` | Manage IPv4/IPv6 group membership. |
| `set_multicast_ttl(int)` | Set the outgoing multicast TTL (IPv4) or hop limit (IPv6), clamped to [0, 255]; 0 keeps the datagrams on this host. |
| `set_multicast_loopback(bool)` | Toggle whether sent multicast packets loop back locally. |

UDP is all-or-nothing: `read_timeout` and `write` succeed for a whole datagram or report an error; there is no partial transfer.

<!-- src: qb/src/qb/io/udp/socket.h -->

### TCP transport: `qb::io::transport::tcp`

`qb::io::transport::tcp` (`qb/io/transport/tcp.h`) is `stream<tcp::socket>` plus `static constexpr bool is_secure() = false`. It inherits the stream's buffered `read()`, `write()`, `publish()`, and buffer-cap controls unchanged. There is no datagram bookkeeping: TCP is a byte stream, so a single logical message may span several reads, and a [protocol](./protocols.md) is responsible for framing.

This is the transport behind asynchronous TCP clients and server-side sessions exposed through `qb::io::use<...>::tcp::client` and `qb::io::use<...>::tcp::server`, documented in [Building network actors](../5_core_io_integration/network_actors.md).

<!-- src: qb/src/qb/io/transport/tcp.h -->

### UDP transport: `qb::io::transport::udp`

`qb::io::transport::udp` (`qb/io/transport/udp.h`) is `stream<udp::socket>` extended with datagram bookkeeping. Because UDP is message-oriented, it sets `static constexpr bool has_reset_on_pending_read = true`, and it tracks per-datagram source and destination endpoints. The flag makes the async components (`use<...>::udp::server` / `client`) frame each datagram ALONE: once the protocol has taken a datagram's complete frames, what is left -- an incomplete trailing frame -- is reported as `on(event::pending_read&&)` and then dropped with the protocol's partial state, so it never becomes the head of the next datagram's frame, another sender's, answered to that sender. The protocol's partial state goes at the end of every datagram, one with nothing left too -- a header alone --, and `start()` drops what the end of the object left of one (since 3.4, Huly QB-1381). A datagram the protocol refuses is dropped and counted (`dropped_reads()`), and the object serves the next (see [Signaling errors](./protocols.md#signaling-errors-not_ok)). A datagram therefore carries whole frames (since 3.3, Huly QB-303); the transport-level `read()` below still appends to the input buffer, for raw use.

Endpoint management — each datagram has an explicit peer:

| Member | Signature | Purpose |
|---|---|---|
| `getSource()` | `const udp::identity&` | Source endpoint of the last successfully received datagram. |
| `setDestination(udp::identity const& to)` | `void` | Set the default destination for subsequent sends via `out()` / `operator<<`. Another destination seals the datagram under construction; the same one seals nothing (since 3.4, Huly QB-1284: with an empty queue it did, so the operands after a refused one began a datagram of their own). |
| `publish(char const* data, std::size_t size)` | `char*` | Enqueue one datagram to the current default destination (the one last set via `setDestination`), a datagram of its own -- one a call. Returns `nullptr` on buffer-cap or size violation. On an async object it asks nothing of the loop, as `publish_to()`. On `udp::server` / `udp::client`, where `publish` unqualified is the async base's (below), spell it `qb::io::transport::udp::publish(data, size)` -- from `qb::`: the name before a `::` is looked up among namespaces and types alone, so `transport::udp` names the transport only where `qb::io` is in scope (inside it, or behind `using namespace qb::io;`). |
| `publish_to(udp::identity const& to, char const* data, std::size_t size)` | `char*` | Enqueue one datagram to a specific destination. Returns `nullptr` on buffer-cap or size violation -- and seals nothing then; one that queues seals the datagram under construction. On an async object it asks NOTHING of the loop, as before 3.4: what it queues leaves with the next write pass. Called by the handler of a message, that is the write half of its dispatch, which sends every datagram the handler queued, 64 a pass at most (since 3.4, Huly QB-1284: a handler's second datagram waited for the object's next read). Anywhere else -- a timer, another object's handler, an object that only writes -- call `ready_to_write()` after it: an expression after it asks for what it takes itself, and for nothing when the transport refuses it whole or an operand throws. |
| `out()` | `ProxyOut&` | A `operator<<`-style sender that accumulates bytes into the current datagram for the current destination. A datagram is what is appended for one destination between two SEALS -- every `write()`, a `read()` that delivers a datagram (the answer to it begins its own, even to the same peer), `setDestination()` to another destination, a `publish_to()` that queues, `close()`, and for an async object its end, its `start()` and the beginning and end of each publish expression -- and it leaves whole or not at all (since 3.4, Huly QB-1284). Through the transport alone the caller's `write()` is the boundary -- a datagram cut is sealed by the next `write()`, which also sends the head if one is queued --; an async object's own publish is ONE datagram an expression (below), and the expression that finds a raw build left OPEN seals it and asks the loop to write it; a raw build asks nothing by itself, and one that something else sealed first -- a read that delivers, another destination, a `publish_to()` -- leaves with the next write pass: its handler's dispatch, or `ready_to_write()` outside one. An append the datagram cannot take (past `MaxDatagramSize` or the write-buffer cap), or whose operand throws -- qb's own `qb::json` among them --, removes the WHOLE datagram, the datagrams queued before it left as they were -- a refused first append leaves no empty datagram to send (since 3.3, Huly QB-304) --, and every later append to it is refused with `EMSGSIZE` until the next seal: a suffix never leaves alone. Through the transport alone the build that was cut leaves its MARK in the queue (since 3.4, Huly QB-1284): a record with no payload, one a build, which `pendingWrite()` counts and nothing ever sends -- the `write()` that meets it retires it, counts the build (`dropped_writes()`) and answers `ErrDatagramDropped`, so `out() << m; while (pendingWrite()) write();` loses the refused message alone, where nothing pending left that loop without the `write()` that seals; on an async object, the write pass that retires the mark and leaves the queue empty hands `on(event::eos)`, where 3.3.0 handed none (an empty queue takes its mark whatever its cap; a queue that holds datagrams, under the cap only, and past it the build is counted at once; a publish expression leaves none). A throw is rethrown once the datagram is removed (since 3.4: the refused operand was left out of a datagram that went on without it, and one that threw part-way left a record that no longer described the queue). `out()` itself begins a datagram when none is pending -- none past the write-buffer cap, nor for a datagram cut since its last seal --: one with no octets is sent if nothing is appended. An operand of an async object's `publish(x)` / `object << x` that the QUEUE has no room for ends the object with `buffer_overflow`, as a queue already at its cap does (since 3.4: it was refused, and the object stayed connected); one past `MaxDatagramSize` refuses its datagram, and the object goes on; `out() << x` itself ends nothing. |
| `close()` | `void` | Closes the transport as `stream::close()` does -- both buffers emptied, the socket closed --, and on POSIX withdraws what the async object had asked of its loop for the head of that queue. The datagram that was being built goes with the queue, however it is emptied -- this `close()`, the base's reached through `stream<udp::socket>`, the base's raw buffer EMPTIED (a partial edit of that buffer is outside the transport's contract) --: its place is believed only while a record fits there (since 3.4, Huly QB-1284: its place outlived the queue, and the next `out() << x` on the transport opened again, with no `setDestination()` nor datagram read in between, took what lay there in the emptied buffer for its record -- `std::bad_alloc`, or a datagram the close had dropped sent again and octets past the buffer sent with it). This `close()` is a seal too: a datagram cut before it is refused no more; the base's seals nothing -- close the transport through its own type. `transport().close()` closes the descriptor alone and keeps the queue. |

`udp::identity` is `qb::io::endpoint` plus a hasher and equality operator, so it can key an unordered map. `getSource()` is updated by `read()` for a datagram it delivers -- never by one it drops, nor by a read that would block; on each successful read the transport also calls `setDestination(getSource())`, so a reply written immediately after a read goes back to the sender by default -- in a datagram of its own: the read seals what was under construction before it (since 3.4, Huly QB-1284).

Datagram I/O at the transport level:

- `read()` reads a single complete datagram (up to `MaxReceivedDatagramSize`) into the input buffer and updates the source identity. A datagram it cannot keep whole is taken off the socket and dropped, never truncated, and the read answers `qb::io::ErrDatagramDropped` (`-3`): one longer than the largest UDP payload (it reads one octet past it to tell; only an AF_UNIX datagram or an IPv6 jumbogram can be), one longer than the room under the read cap (`EMSGSIZE` as the system error), one there is no memory to keep (`ENOMEM`, `WSAENOBUFS` on Windows), on Windows what the system reports of one datagram -- `WSAEMSGSIZE`, and the ICMP reports `WSAECONNRESET` / `WSAENETRESET` of an earlier send on a socket that still reports them --, and on POSIX the reports a CONNECTED socket (one converted from an `io::socket`) delivers of an earlier send: `ECONNREFUSED`, a host or network unreachable or down, a path's `EMSGSIZE`, and the other hard ICMP reports Linux delivers there (`ENOPROTOOPT`, `EPROTO`, `ENONET`; over IPv6 `EACCES` for a destination administratively prohibited -- a security module's refusal of every read answers `EACCES` too, which no read consumes: one peek that does not wait tells them apart, and a read refused again is the socket's). A datagram whose sender's address no endpoint holds -- XNU binds an AF_UNIX path past `sun_path` -- is dropped the same (`ENAMETOOLONG`), never delivered under a prefix of its address. A socket with `IP_RECVERR` set keeps its reports on its error queue, which only its owner drains (`MSG_ERRQUEUE`): set it only to read that queue yourself. With the buffer already past a cap set under it, the read answers `ErrBufferLimitExceeded` without touching the socket.
- `write()` sends the next complete datagram from the output buffer. UDP sends are all-or-nothing, so each call either consumes the whole queued datagram on success or reports the error — there is no partial-send offset. Every call seals the datagram under construction, whatever it sends or keeps: what is appended after it begins its own datagram, and a datagram cut since its last seal is refused no more (since 3.4, Huly QB-1284: a head kept for a would-block was never retired, and the next answer to the same peer went into the previous one's record). A send the system refuses for its datagram -- its size (on macOS past the socket's send buffer too: `set_buffer_size()`), its destination (unreachable, down, an address this socket cannot use or of another family, a port 0 on Linux, and on macOS from a socket bound to every address, a broadcast the socket may not send, an AF_UNIX peer gone, unnamed, no datagram socket or that shut its receiving side, none at all, a firewall) -- retires that datagram and answers `ErrDatagramDropped`: the next call sends the next one. So does the mark of a raw build that was cut (`out()`, above). A refusal of that kind answered to a socket CONNECTED over IP may be the report of an EARLIER send -- a port unreachable for a datagram already gone, handed to the next call --: on POSIX it is counted (`dropped_writes()`), and the datagram that met it is sent once more in the same call -- it leaves when the peer is back, is dropped when that send is refused for it too, and a peer gone for good costs one `write()` a datagram (since 3.4, Huly QB-1284; a socket that is not connected pays one `getpeername()` at such a refusal). So does, on POSIX, a datagram to an AF_UNIX destination that does not read, its queue full -- named, or the peer a connected socket sends to with none --: retried, that send came back at once, for ever, ahead of every other datagram. Linux answers it with a would-block, as it answers the socket's own buffer full and the peer it is connected to -- one more send, made at once and never waited for, tells whose refusal it was (what is charged to the socket is read first, `SIOCOUTQ` against `SO_SNDBUF`, and a refusal that no longer holds sends the datagram) --, XNU and the BSDs with `ENOBUFS`: dropped at that refusal. A peer that reads slower than it is written to loses what its queue cannot take, as a UDP peer does -- Linux holds `net.unix.max_dgram_qlen` + 1 datagrams at a socket not connected to the sender (11 by default, 513 where systemd raised it), macOS 4096 octets. On Linux the peer a socket is connected to is waited for, woken as it reads, and the socket's own buffer full is waited for, without spinning: what its peers have not read stays charged to it -- once that fills the buffer every send is refused and the datagram kept, and what is published meanwhile queues up to `max_write_buffer_size()`: the datagram that queue has no room for is refused (`EMSGSIZE` from `publish_to()` and `out() << x`), and the async object's own `publish(x)` / `object << x` ends it for it with `buffer_overflow` --, and from a quarter of that buffer Linux reports the socket unwritable while its sends still succeed, and wakes it only once its peers have read down to that quarter. So a head named to an AF_UNIX destination is written without waiting for a writability (`head_writes_on()`): on in the same pass, 64 datagrams a pass at most as for any destination, and the async object asks its loop for a pass at its next iteration for what a pass left and for what `publish()`, `ready_to_write()` or `start()` find queued outside a read -- an object that only writes no longer waits there. The pass asked comes at an iteration as any other -- under a core's poll cadence, a blocking turn or a park too -- and is dropped when the object stops or ends; an object that is not started asks nothing. A datagram KEPT for a would-block asks for none at the next iteration, where it would come back for ever: it is tried again when a writability is reported, at the object's next read or publication, and otherwise later, at a bounded rate -- 1 ms after it was kept, the wait doubled each time it is kept again, 50 ms at most: twenty tries a second while it stays kept and nothing is published, each two system calls on Linux while the socket's own buffer is still full (what is charged to it is read before anything is written), three when the datagram leaves, seven when the connected peer refuses it again. A publication is not held to that rate, by design: made outside the dispatch of a message, it has the kept datagram tried at the loop's next iteration -- three system calls while the buffer is still full, five when the connected peer refuses it again --, and a publish the transport refuses whole, or that an operand's throw cut, asks for nothing. It leaves within 50 ms of the room its peers make, however little they read -- before, with more than a quarter of the buffer held by a peer that does not read, the peers that had filled the rest could read all of it and nothing tried the kept datagram again. A datagram with no destination is not tried later: it waits for a writability, which comes for a peer that reads when everything charged to the socket is that peer's; a connected socket that also sends to other sockets by name, one of which leaves more than a quarter of its buffer unread, names its peer to have it tried. `dropped_reads()` and `dropped_writes()` count what was dropped each way, a datagram the object's protocol refused among the reads: a drop is silent, and a count that rises with every send tells a refusal that is the whole socket's in practice -- a firewall, a network down -- which ends nothing. A failure of the socket itself is reported as such, and ends the object -- its shutdown for sending among them (`EPIPE`, `WSAESHUTDOWN`), which qb never makes on a socket it keeps -- an object that ended itself keeps its socket as it is. Closing a socket shuts it down first, as in 3.3.0 (`qb::io::socket::close()`, the transport's `close()`, `udp::socket::disconnect()`, which shuts it down and leaves it open): a documented limit, on Linux -- the shutdown, taken on any socket, reaches every holder of a shared descriptor (`dup()`, `fork()`, SCM_RIGHTS, a socket-activation manager; a listener stops listening for all of them, read), and `close(QB_SD_NONE)` closes without it; macOS and the BSDs take the shutdown of a connected socket alone and refuse an unconnected datagram socket's and a listener's (`ENOTCONN`, measured). On Linux an AF_UNIX destination that shut its receiving side answers `EPIPE` too: a datagram NAMED to such a destination, other than the peer the socket is connected to, is that destination's, dropped and counted. On macOS an AF_UNIX peer that shut its receiving side answers `EINVAL` to every send that reaches it: the object ends there too; and a connected AF_UNIX datagram object whose peer is gone ends at its next send to that peer, named or not -- a new socket bound at the path is not the peer (Linux: a socket adopted connected -- `udp::socket(io::socket &&)` -- sends a datagram named to its peer unnamed, through the association, and a peer gone answers `ECONNREFUSED`, a server bound at the path again not reached; so do a socket pair's end, a peer that took a name later and a socket connected behind the object; the object then closes its socket, as one its peer ends always does -- only an object that ended itself keeps it; macOS: `ECONNRESET`) -- Huly QB-1284, measured on Linux 7.0. A destination never set -- an empty `udp::identity` -- names no address: a connected socket sends to its peer, an unconnected one refuses the datagram. A connected socket answers its peer -- the source of what it read, named -- on every system: macOS and the BSDs refuse a destination named to a connected socket (`EISCONN`), so `udp::socket::write()` sends one named to that peer unnamed; one named to another destination stays refused, and is dropped. An AF_UNIX destination that names no path -- what those systems report for every unbound socket -- names the peer only of a socket bound to no path itself: one end of a socket pair answers the other, and a bound end never answers its pair for an unbound third socket. An AF_UNIX path names the peer as the system resolves it, a C string, whatever length it was bound or is sent with -- the whole of a `sockaddr_un`, `SUN_LEN()`, its octets and one NUL -- and an abstract name by every octet; another spelling of the same path is another name. A `transport::udp` is neither copied nor moved. A queued payload exceeding `MaxDatagramSize` is rejected with `EMSGSIZE`.
- The async components (`udp::server`, `udp::client`, `async::input` / `async::output` on `transport::udp`) take `ErrDatagramDropped` for what it is: a served dispatch -- what is queued to write is written in the same pass --, the next datagram read, or written, at the next readiness, and the object goes on -- what concerns one datagram never ends an object that serves every peer (since 3.4, Huly QB-1284: a datagram past the cap ended it as an overflow, a refused send or a Windows ICMP report as a system error). `udp::socket::init()`, and its conversions from an open `io::socket`, turn the two Windows ICMP reports off (`SIO_UDP_CONNRESET`, `SIO_UDP_NETRESET`).

- An async object over this transport (`async::output<>` / `async::io<>`: `udp::server`, `udp::client`) sends ONE datagram a PUBLISH EXPRESSION: what `*this << a << b << end;`, `publish(a, b) << c;` or `publish() << a << b;` appends, or one builder held by name during its scope (`auto &&d = publish(); d << a; d << b;`) while nothing else touches the object's datagram (another expression or builder, `publish_to()`, another destination or a `write()` seals it there, what the builder took before staying queued, complete; a raw `out()` append goes into it) -- two statements, two events, two handlers are two datagrams, whatever the loop does between them, and batching several messages into one datagram is one expression or one named builder. `publish` unqualified is the async base's in `udp::server` and `udp::client`, which bring it into their scope; a class of your own over an async base and `transport::udp` -- both declare the name, and it is ambiguous there -- writes `using qb::io::async::io<Mine>::publish;` (or `output<Mine>`), or publishes with `*this << a`. The transport's is then `qb::io::transport::udp::publish(data, size)`, spelled in full, and `publish(<a pointer to char>, <an integer>)` is refused at compile time -- it would be two operands, `publish("abc", 3)` the datagram "abc3" --: write `publish() << text << number`. An integer there is no character type nor `bool`: a text and a character or a flag -- `publish("PONG", Protocol::end)`, `publish(name.c_str(), '\n')`, `publish("on=", true)` -- have one reading, two operands, and compile as they do on a stream object (`signed char` and `unsigned char`, the `int8_t` / `uint8_t` lengths, are integers). The expression begins by sealing whatever was open (a raw `out()` build, the head of an expression one of its operands interrupted -- and asks the loop to write it) and ends with itself. It leaves whole or not at all: an operand refused -- past `MaxDatagramSize`, past the write-buffer cap, or once the object ends -- or a throw -- an operand's own, or anything that unwinds the expression or the builder's scope -- cuts it, and the operands after a refusal or a throw in it are refused; nothing else is touched, the datagrams before it leave. A refusal for the cap ends the object (`buffer_overflow`), whichever operand met it; the loop is asked for what an expression took and is still queued -- what a seal not its own completed of it included --, never for a datagram it cut nor for an empty queue (no `event::eos` for those) nor of an object that is ending; `publish_to()`, the transport's `publish(data, size)` and a raw `out()` build ask for nothing (above): what a handler queued through them leaves with its dispatch's write half, every datagram. **The pace (since 3.4, Huly QB-1284).** A write pass of an async datagram object writes what is queued, 64 datagrams at most (`async::detail::datagrams_a_pass`), whatever their destinations; what it leaves on that budget is written before the object reads again -- the reads are suspended for one iteration of the loop, and the object's own next pass, asked of that loop, gives them back before it writes: a pass an iteration, the loop's other watchers served between two, and nothing else has to happen for the object to read again (no writability the system reports -- Linux withholds a connected AF_UNIX datagram socket's until its peer has read --, no datagram left to write: an application may write what a pass left itself, in `on(event::pending_write)`) --, so the queue of an object that answers every request stays under what one request queues. On Windows the reads wait for the writability the system reports. Only while the writes are made: a would-block keeps its head, a `write()` of a component's own that takes nothing ends the pass where it is met (called once a pass), and neither suspends the reads. An object that is ending -- a handler that answers, then calls `disconnect()` or `stop()` -- writes its whole queue in that last pass: no budget there, the bounds are the write-buffer cap and the socket's own refusal, and what the socket refuses then stays queued for a restart -- lost with the object when it is destroyed instead. An object DESTROYED with datagrams queued, neither ended nor stopped first, has sent what its last pass wrote, 64 datagrams at most (3.3.0: one): `disconnect()` and `stop()` send them all. A publish expression must not contain a `co_await`, nor an operand that runs the loop (a nested `run()`, qbm-redis's `Redis::await()`), and a builder held by name must not be held across either: the datagram may be split where the loop ran -- the head leaves alone --, and a coroutine frame destroyed at that suspension ends it as a normal end, the head leaving, unless another exception unwinds then, which cuts it; a build without NDEBUG asserts the rule at each operand and at a normal end -- keyed on the loop's iteration count, an aid and no guarantee: under a `VirtualCore`, whose pass does not always run the loop, the same misuse may stop one run and pass another. Await into a local first, `auto v = co_await f(); *this << a << v;` -- and on an object that reads, whose every read that delivers makes its sender the destination, save the source before the await, or the answer goes to the sender of the last datagram read: `auto to = getSource(); auto v = co_await f(); setDestination(to); *this << a << v;` -- `to` a copy (`const auto &to` names the object's own source, which every read rewrites), and the object's destination from then on, until its next read that delivers: what a timer or another coroutine publishes meanwhile goes to `to`. Where the destination must stay what it is, `publish_to(to, data, size)` then `ready_to_write()`. `operator<<` and `publish()` of such an object return the datagram as it is built (an internal builder, neither copied nor moved), no longer the object: `auto &&r` and `auto r` hold it by name as `publish()` returns it, `const auto &r` too (no `<<`, its end delayed to that scope's end), `auto &r` does not compile, and a name bound past a second `<<` holds the datagram the same (`auto &&r = object << a << b;`); a builder held by name must not outlive the object. Each operand goes to the datagram's own `<<`, which the transport's pipe writes: a `pipe<char>` at any position. An application's free `operator<<` TEMPLATE for its own type serves a datagram object again: a const operand after the first of a chain -- 3.3.0's octets, in the expression's one datagram --, an operand of `publish()` and one chained to what `publish()` returned (both ambiguous in 3.3.0) are given the DATAGRAM being built for their stream, and what the operator writes there, one chain or several statements, goes into that one datagram (the builder's own `<<` is a member of a base of it: the application's template is the better match for it, as it is for the object). A const operand that comes FIRST on the object, `*this << x`, is given the object, as in 3.3.0: written `return s << a << b;` its chain is one datagram, as it was (what the chain returns converts to the object), and written as statements it publishes one datagram a statement. A NON-const operand or an rvalue for a template that takes `T const &` is not portable: first on the object, clang, clang-cl and MSVC refuse it as ambiguous and g++ takes it with a warning; to `publish()`, clang refuses it and g++ takes it. Pass it const, or give the type a `qb::allocator::pipe<char>::put<T>` specialization, as `qb::json` has -- every position takes it on every compiler --, or format the value first. That put appends to the pipe it is given and must not touch the object it is put into -- no publish to it, no raw `out()` append, no `publish_to()`, no other destination, no `write()`, no read, no `close()`: while a put runs the datagram's record has no padding and its sizes are not written, so a seal made there left the append writing them where no record is, and an append nested in it counts its own padding as payload (3.3 and before the same). A build without NDEBUG asserts it where the touch is made, a raw append and a touch that a throw follows included; a release build checks nothing -- a check costs every append two to eight instructions --, and the misuse is undefined behaviour there. An operand's EVALUATION may publish to the same object: it runs before the append. A derived class's `operator<<` that forwards to the base's publishes a datagram an operand (since 3.4, Huly QB-1284: a datagram had no rule for its end).

These transports back `qb::io::use<...>::udp::client` and `qb::io::use<...>::udp::server`.

<!-- src: qb/src/qb/io/transport/udp.h; qb/src/qb/io/udp/socket.cpp (write: the EISCONN answer); qb/src/qb/io/system/sys__socket.cpp (sendto, recvfrom) -->

### Acceptance transport: `qb::io::transport::accept`

`qb::io::transport::accept` (`qb/io/transport/accept.h`) wraps a `tcp::listener` so an asynchronous acceptor can treat "a new connection is ready" as a readable event. Its `read()` accepts one connection and returns the accepted socket's native handle; `getAccepted()` hands back the `tcp::socket`. An accept that fails while the listening socket is still sound is told as `EWOULDBLOCK`, and the acceptor goes on (since 3.4 on Windows as on Linux, Huly QB-1383). One pending connection's error is of that kind: `ECONNABORTED` everywhere, `WSAECONNRESET` on Windows, `EPROTO` on POSIX, and on Linux the network errors its accept(2) page says to treat like `EAGAIN` (`ENETDOWN`, `ENOPROTOOPT`, `EHOSTDOWN`, `ENONET`, `EHOSTUNREACH`, `EOPNOTSUPP`, `ENETUNREACH`). So is a want of descriptors or memory (`EMFILE`, `ENFILE`, `ENOMEM`, `ENOBUFS`; `WSAEMFILE`, `WSAENOBUFS` on Windows), and `EPERM` on Linux, a firewall's rule: the connection may wait in the backlog, so the acceptor stops watching the listening socket for 100 ms, then accepts again, until an accept succeeds. `stop()`, `pause_reading()` and `disconnect()` hold meanwhile. Any other error is the listening socket's: it ends the acceptor, whose `on(event::disconnected&&)` is told it. The secure counterpart is `transport::saccept`. These are wired automatically by `qb::io::use<...>::tcp::acceptor`; application code rarely touches them directly.

<!-- src: qb/src/qb/io/transport/accept.h -->

### Where `transport::stcp`, `transport::file`, and QUIC fit

- **`transport::stcp`** (`qb/io/transport/stcp.h`) is `stream<tcp::ssl::socket>` with `is_secure() == true`. Its `read()` is one read of the TLS socket, and its `held_input()` says what that read left decrypted inside OpenSSL (`SSL_pending()`): the async bases dispatch the component again for it, so decrypted application bytes are not stranded. See [Secure (SSL/TLS) transport](./ssl_transport.md).
- **`transport::file`** (`qb/io/transport/file.h`) is `stream<sys::file>` for buffered local-file I/O: `read()` fills `in()` and `write()` commits `out()`, both through the descriptor's ordinary blocking calls. (Until 3.3 an override made `write()` a placeholder that returned `0` and wrote nothing.) Filesystem watching is covered in [the asynchronous I/O model](./async_system.md).
- **QUIC** is not a `stream`-based transport. It is a reactor-driven endpoint over UDP; see [QUIC transport](./quic_transport.md).

### Transport comparison

| Transport | Base | Wraps | Secure | Message model | Distinctive trait |
|---|---|---|---|---|---|
| `transport::tcp` | `stream<tcp::socket>` | `tcp::socket` | no | byte stream (a [protocol](./protocols.md) frames it) | plain buffered read/write |
| `transport::udp` | `stream<udp::socket>` | `udp::socket` | no | datagram (message-oriented) | per-datagram source/dest; `has_reset_on_pending_read` |
| `transport::stcp` | `stream<tcp::ssl::socket>` | `tcp::ssl::socket` | yes | byte stream | `held_input()` counts what a read left decrypted inside OpenSSL (`SSL_pending()`) |
| `transport::accept` / `saccept` | — (used as an `_IO_` type, not a `stream`) | `tcp::listener` | n/a | one connection per `read()` | remaps transient accept errors to `EWOULDBLOCK` |
| `transport::file` | `stream<sys::file>` | `sys::file` | no | byte stream | local file I/O; blocking `read()` / `write()` |

## Examples

### Blocking TCP connect with a timeout

A standalone socket use, with no event loop, showing the `qb::duration`-bounded connect.

```cpp
#include <qb/io/tcp/socket.h>
#include <qb/io.h>
#include <qb/system/time.h>
#include <cstring>                                 // std::strlen

using namespace qb::time_literals;                // brings in 3s, 2s, …

int main() {
    qb::io::tcp::socket sock;
    if (sock.init() != 0) {                       // open an IPv4 SOCK_STREAM socket
        qb::io::cerr() << "init failed\n";
        return 1;
    }

    // Bound the TCP handshake to 3 seconds; non-positive durations poll once.
    qb::io::endpoint ep = qb::io::endpoint().as_in("127.0.0.1", 8888);
    if (sock.connect(ep, 3s) != 0) {              // 0 == SocketStatus::Done
        qb::io::cerr() << "connect failed/timed out: " << qb::io::socket::get_last_errno() << '\n';
        return 1;
    }

    const char *msg = "ping\n";
    sock.write(msg, std::strlen(msg));

    char    buf[256];
    const int n = sock.read(buf, sizeof(buf));
    if (n > 0)
        qb::io::cout() << "received " << n << " bytes\n";
    sock.disconnect();
    return 0;
}
```

<!-- src: qb/src/qb/io/tcp/socket.h (connect timed overload), qb/tests/io/system/async/async-connect-timeout.cpp -->

### Reading a UDP datagram with a timeout

`read_timeout` waits up to a `qb::duration` for one datagram and fills the sender endpoint.

```cpp
#include <qb/io/udp/socket.h>
#include <qb/io.h>
#include <qb/system/time.h>

using namespace qb::time_literals;

int main() {
    qb::io::udp::socket sock;
    if (!sock.init())                 // init() returns bool for UDP
        return 1;
    sock.bind_v4(9090);               // receive on UDP/9090

    char             buf[qb::io::udp::socket::MaxReceivedDatagramSize]; // any UDP datagram whole
    qb::io::endpoint sender;

    const int n = sock.read_timeout(buf, sizeof(buf), sender, 2s);
    if (n < 0) {
        qb::io::cerr() << "no datagram within 2s (or error)\n";
        return 1;
    }
    qb::io::cout() << "got " << n << " bytes from a peer\n";
    return 0;
}
```

<!-- src: qb/src/qb/io/udp/socket.h -->

### Asynchronous TCP client and server

In production code you do not call the socket API directly; you derive from the `qb::io::use<...>` helpers, which wrap `transport::tcp` and a [protocol](./protocols.md) into an event-loop-driven session. The client connects with `transport().connect_v4(...)`; the server listens with `transport().listen_v4(...)`.

```cpp
#include <qb/io.h>
#include <qb/io/async.h>
#include <qb/io/protocol/text.h>

// Server-side session: one instance per connected client.
class Session : public qb::io::use<Session>::tcp::client<class EchoServer> {
public:
    using Protocol = qb::protocol::text::command<Session>; // newline-framed text

    explicit Session(IOServer &server) : client(server) {}

    void on(Protocol::message &&msg) {
        *this << "echo: " << msg.text << Protocol::end;    // reply through the buffer
    }
};

class EchoServer : public qb::io::use<EchoServer>::tcp::server<Session> {
public:
    void on(IOSession &) {}                                // called per new session
};

int main() {
    qb::io::async::init();                                 // one event loop per thread

    EchoServer server;
    server.transport().listen_v4(8888);                    // bind + listen on TCP/8888
    server.start();                                        // begin accepting

    while (true)
        qb::io::async::run(EVRUN_NOWAIT);                  // drive the loop
}
```

<!-- src: examples/02-io/03-tcp.cpp (adapted) -->

The snippet above is a minimal echo session distilled to the transport calls. The shipped example builds the same `use<>::tcp::server<Session>` / `use<>::tcp::client<Manager>` pair, but its session (`ServerClientHandler`) answers a six-command line protocol — `help`, `time`, `echo <text>`, `stats`, `quit`, `shutdown` — rather than echoing every line, and its `main()` runs the server and the client on separate threads — each calling `qb::io::async::init()` for its own loop — driving the server loop under a run flag rather than `while (true)`.

### Asynchronous UDP client and server

The UDP client sets a destination before each send; the UDP server replies to the source of the datagram it received last (the transport sets that as the default destination on read).

```cpp
#include <qb/io.h>
#include <qb/io/async.h>
#include <qb/io/protocol/text.h>

class UDPServer : public qb::io::use<UDPServer>::udp::server {
public:
    using Protocol = qb::protocol::text::command<UDPServer>;

    void on(Protocol::message &&msg) {
        // The read path already pointed the default destination at the sender,
        // so this reply goes back to whoever sent the datagram.
        *this << "Response to: " << msg.text << Protocol::end;
    }
};

class UDPClient : public qb::io::use<UDPClient>::udp::client {
public:
    using Protocol = qb::protocol::text::command<UDPClient>;

    void on(Protocol::message &&msg) {
        qb::io::cout() << "client received: " << msg.text << '\n';
    }
};

int main() {
    qb::io::async::init();

    UDPServer server;
    if (server.transport().bind_v4(9090))                  // non-zero == bind error
        return 1;
    server.start();

    UDPClient client;
    client.transport().init();                             // open the client socket
    client.start();

    client.setDestination(qb::io::endpoint().as_in("127.0.0.1", 9090));
    client << "Hello from UDP client!" << UDPClient::Protocol::end;

    for (int i = 0; i < 100; ++i)
        qb::io::async::run(EVRUN_NOWAIT);
}
```

<!-- src: examples/02-io/04-udp.cpp -->

## Pitfalls

- **Sockets are move-only.** Copy construction and assignment are deleted; the destructor closes the handle. Move to transfer ownership (for example, an accepted socket from a listener into a session). Use `release_handle()` only when something else has taken responsibility for closing the fd.
- **TCP peer close is `read() == -1` with system error zero.** The wrapper converts native `recv() == 0` to that result. A non-blocking socket with no data also returns `-1`, but preserves `EWOULDBLOCK`/`EAGAIN`; inspect the system error to distinguish them.
- **`connect`-family success is `0`, not `true`.** These return `int`; `0` is `SocketStatus::Done`. Comparing the result against `qb::io::SocketStatus::Done` works because that enumerator equals `0`. Do not treat a nonzero return as success.
- **`udp::socket::init()` returns `bool`; `tcp::socket::init()` returns `int`.** For UDP, `true` means success; for TCP, `0` means success. Check the right sense.
- **UDP is all-or-nothing.** A datagram larger than `MaxDatagramSize` (65507) is rejected with `EMSGSIZE`, not truncated or split. Fragment large payloads at the application layer; the transport will not do it for you.
- **Timed waits use `qb::duration`.** `connect(ep, wtimeout)` and `read_timeout(...)` take a `qb::duration` (a `std::chrono::nanoseconds` span). Non-positive durations are clamped to zero (poll once), not treated as "wait forever."
- **Buffer caps are a DoS guard, not a soft limit.** At the stream layer a read with the input buffer already at `max_read_buffer_size()` returns `ErrBufferLimitExceeded` (`-2`) and `stream::publish` returns `nullptr`; at the CRTP layer both become a disconnect (`buffer_overflow`, reason `-3`). Network-facing components should keep the defaults rather than raising the cap to `SIZE_MAX`.
- **A composition of an async base and a transport needs a destructor that stops the watcher.** The transport is destroyed first and takes the fd with it; nothing in the type system asks for the `~T() { this->_async_event.stop(); }`. See [the CRTP sandwich](#the-crtp-sandwich-and-the-one-rule-the-type-system-does-not-enforce).
- **Do not drive sockets directly inside an actor.** The blocking socket calls shown above are for standalone or test code. Inside the runtime, derive from `qb::io::use<...>` so reads and writes run on the non-blocking event loop instead of stalling a `VirtualCore`. Note that even the *asynchronous* connect resolves a hostname synchronously before it suspends — see [what has no coroutine form](./gaps.md#hostname-resolution-is-synchronous--including-inside-co_await-tcpconnect). And see [Building network actors](../5_core_io_integration/network_actors.md).

## See also

- [The async runtime](./async_system.md) — the event loop turn that drives every step of the journey above.
- [What has no coroutine form](./gaps.md) — why there is no `co_await accept()` and no `co_await session.read()`, and what to do instead.
- [The pipe](../0_foundations/buffers.md) — the cursor model behind `read()`, `flush()`, `publish()` and the partial-write path.
- [Building network actors](../5_core_io_integration/network_actors.md) — the `qb::io::use<...>` client/server mixins that wrap these transports.
- [Framing messages with protocols](./protocols.md) — turning the TCP byte stream into discrete messages.
- [Secure (SSL/TLS) transport](./ssl_transport.md) — `transport::stcp` and the secure socket/listener.
- [QUIC transport](./quic_transport.md) — the UDP-based, reactor-driven QUIC endpoint.
- [Time vocabulary](../0_foundations/time.md) — `qb::duration`, `qb::mono_time`, and `qb::wall_time`.
