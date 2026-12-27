# Native QUIC and HTTP/3 transport

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported) — 90fa721f

`qb-io` exposes QUIC as an optional asynchronous I/O family built on libngtcp2 and OpenSSL: a reactor-driven endpoint owns one UDP socket, hands every datagram to the ngtcp2 backend — which routes it by connection id — and dispatches typed lifecycle events for connections, streams, and datagrams. It is a **callback surface with no coroutine form at all**; see [what has no coroutine form](./gaps.md#quic-has-no-coroutine-surface-at-all) for why.

**Prerequisites:** [qb-io overview](./README.md) · [Transports](./transports.md) · [SSL/TLS transport](./ssl_transport.md) — **See also:** [Protocols](./protocols.md) · [The async runtime](./async_system.md) · [What has no coroutine form](./gaps.md)

## Summary

QUIC in `qb-io` is transport infrastructure only. The layer owns UDP sockets, timers, connection-id routing, streams, stream credit, resets, stop-sending, datagrams, and typed lifecycle events. Request/response semantics such as HTTP/3 framing and QPACK belong to higher modules such as `qbm/http`, not to `qb-io`. The default Application-Layer Protocol Negotiation (ALPN) identifier is `h3`, so an endpoint is wired for HTTP/3 out of the box, but the transport itself carries opaque stream bytes.

The feature is gated at build time, and it is worth being precise about *what* the gate removes. **The QUIC types always compile**: `quic.cpp` is unconditionally in the library's sources, all six headers are unconditional, and `use<_Derived>::quic` sits inside no `#ifdef` — unlike `use<>::tcp::ssl`. What `QB_HAS_QUIC` gates is the **native backend's body** and what `make_native_backend()` returns. An endpoint declared in a QUIC-off build compiles and links; `listen` or `connect` throws on a default endpoint with no backend, while a backend supplied through `set_backend()` bypasses that availability check. Branch on `qb::io::quic::available()` before **native** use, or on `QB_HAS_QUIC` at compile time — and note that `available()` is a compile-time constant: for whether the OpenSSL crypto helper actually initialised at process start, ask `qb::io::quic::native_backend_ready()`.
<!-- src: qb/src/qb/io/CMakeLists.txt:85 (quic.cpp unconditional), qb/src/qb/io/async.h:147 (use<>::quic is not #ifdef'd), qb/src/qb/io/quic.cpp:3752-3761 (make_native_backend), qb/src/qb/io/async/quic/endpoint.h:530-539,1885-1915 (injected backend), qb/src/qb/io/quic/types.h:122 (available), :140 (native_backend_ready) -->

## Build

QUIC is controlled by the tri-state CMake cache variable `QB_WITH_QUIC`, which defaults to `AUTO`.

| Value           | Behavior                                                                       |
| --------------- | ------------------------------------------------------------------------------ |
| `AUTO` (default)| Enable QUIC if and only if libngtcp2 is found; stay quiet when it is absent (one this build directory found and lost stops the configure, below). |
| `ON`            | Require libngtcp2; warn and disable QUIC if it (or SSL) is missing (one this build directory found and lost stops the configure, below). |
| `OFF`           | Disable QUIC outright.                                                          |

In `AUTO` and `ON` alike, a libngtcp2 whose OpenSSL crypto helper links another OpenSSL major than qb
disables QUIC with a warning that names the libraries and, where the helper's listing gives a path, the
`OPENSSL_ROOT_DIR` to pass: two OpenSSL majors in one process crash at the first QUIC handshake. Every `libssl`
and `libcrypto` read, the helper's and qb's, must be one major: a cache that kept qb's `libcrypto` on another
major than the `libssl` it found again is two majors too (Huly QB-1185; on Linux and macOS qb's own OpenSSL check
stops the configure on such a cache before QUIC is considered, QB-1190).
Two copies of one major -- a static `libssl` in qb beside the shared one the helper loads, or, on macOS where the
listing names paths, one major from two prefixes -- keep QUIC and print a warning: one release in two copies
was measured to work on macOS, but OpenSSL's ABI promise does not cover an object one copy hands the other.
The module reads the dependency lists of the helper and of qb's own `libssl` and `libcrypto` (`otool -L` on macOS,
of the file the install name names -- `otool -D`, what a binary records and dyld loads, which after a Homebrew
upgrade that kept the old keg is the new library, not the one found; `readelf -d` / `objdump -p` on ELF; static
archives are not read: no answer, never a guess). On Windows the library found is an import library: the module
reads the DLL name it records (MinGW's carries a suffix, `libngtcp2_crypto_ossl-0.dll`) and the DLLs that DLL
imports, from the `bin` directory beside its `lib` directory -- vcpkg's and MSYS2's layout -- or beside the import
library, with `objdump -p` where the toolchain names one (MinGW's), else `dumpbin /DEPENDENTS` beside MSVC's linker
or on `PATH`, else `llvm-objdump -p`; OpenSSL names its DLLs by major (`libssl-3-x64.dll`, `libssl-4-x64.dll`), so
MSYS2's packages, or an installer's OpenSSL beside vcpkg's, that would load two of them in one process disable QUIC
there too, the warning naming the DLL read and the entries FindOpenSSL caches on Windows (`LIB_EAY*`, `SSL_EAY*`)
(Huly QB-1184). What Windows does not check: qb's own side is its headers' major (MSVC's FindOpenSSL hands
optimized/debug lists that name no one file, and a DLL's imports do not name the DLL itself), so a cache cleared in
part is not seen there; an import library whose DLL is in neither place, or a static triplet, gives no answer; and
which file of a DLL's name the loader takes at run time -- the executable's directory first, where qb's tests get
vcpkg's -- is not read, nor a DLL loaded by name at run time. A number that is not the release's major -- FreeBSD names OpenSSL 3's `libssl.so.30` -- is compared as it
reads, which is two majors beside a major taken from headers: such hosts are outside the platforms qb supports.
`QB_REQUIRE_FEATURES=ON` makes two majors a configure error.

The files read -- the libraries, the files they resolve to and their install names, and qb's `opensslv.h` -- are
inputs of the configure, QUIC or not (on Windows, where qb's own libraries are not read, the helper's import library,
the DLL it names and qb's `opensslv.h`, once the helper is found): a package update that rewrites one, moves the
link that names one or removes it re-runs the check at the next `cmake --build` (Ninja, Makefiles). A path the search had found whose file is gone
is searched again, pkg-config asked again; found nowhere else, the configure stops and names it -- even in `AUTO` --
until a search finds it, its feature is turned off (`QB_WITH_QUIC=OFF` for libngtcp2, `QB_WITH_SSL=OFF` for
OpenSSL) or the build directory starts afresh. A path set by hand or by a parent project (a superbuild names a library
it builds), or found by a parent's own search before qb's, is kept as given; a build directory configured before qb
recorded its searches needs one `--fresh` to start. A library replaced
at the same path by a file older than the build directory, which a build tool cannot tell from no change, is
reported by `qb-io-test-unit-ngtcp2-openssl-listing` ("reconfigure"); one dated in the future by a skewed clock
re-runs the configure at every build. Pointing `OPENSSL_ROOT_DIR` elsewhere re-runs nothing: an existing build
directory keeps the OpenSSL it found cached, so reconfigure it with `--fresh`. The check compares libraries (the
major of the headers in `OPENSSL_INCLUDE_DIR` when qb's libssl is static or cannot be read); that the headers
compiled are the found OpenSSL's is `qb-io-test-unit-openssl-headers`' (Huly QB-1180). An installed qb built with
QUIC compares again at `find_package(qb)` -- the libngtcp2 the consumer finds against the OpenSSL the consumer links
-- and two majors make qb not found, with the remedy: QUIC is compiled in, the consumer cannot turn it off (Huly QB-1183, QB-1256).
So does a libngtcp2 older than the release qb was built against within its major, or of another major (its major and
minor, a development snapshot older than the release it precedes; the 1.16.0 floor, any major, where that release was
not recorded): within one major, libngtcp2 runs what an older release of it built, not what a newer one did, and a new
major may drop what the last one deprecated. One whose version nothing tells, or that is no release number, is said,
and not compared (Huly QB-1284).

<!-- src: qb/cmake/qbConfig.cmake:168-169 -->
<!-- src: qb/cmake/qbDependencies.cmake:276-303, qb/cmake/qbOpenSSL.cmake:52-152, qb/cmake/qbOpenSSL.cmake:604-764 -->
<!-- src: qb/cmake/qbConfig.cmake.in:338-401 (the release an installed qb needs of libngtcp2), qb/cmake/qbConfig.cmake.in:532-615 (the one found, compared) -->

```sh
cmake -DQB_WITH_QUIC=ON ...
```

QUIC requires SSL. If `QB_HAS_SSL` is false, QUIC is disabled regardless of `QB_WITH_QUIC`; under `AUTO` the disable is silent, under `ON` it warns. libngtcp2 is resolved through `find_package` only and is never fetched; the custom `FindNgtcp2.cmake` module creates the imported targets `Ngtcp2::ngtcp2` and `Ngtcp2::crypto_ossl`. A successful detection defines the `QB_HAS_QUIC` compile macro that guards all QUIC code. The native backend currently targets the ngtcp2 OpenSSL helper APIs; the GnuTLS helper package is a different backend, not a link-compatible substitute.

```cpp
// src: qb/src/qb/io/quic/types.h:121-137
#include <qb/io/quic.h>

if (!qb::io::quic::available()) {
    // qb::io::quic::unavailable_reason() returns a human-readable message
    // when QUIC was not compiled in.
    return;
}
```

> **Note for CI — `ON` does not fail the build.** A runner without libngtcp2 configured with `QB_WITH_QUIC=AUTO` disables QUIC silently; with `=ON` it prints a `message(WARNING)`, sets `QB_HAS_QUIC` false and carries on. The knob that turns a missing dependency into a `FATAL_ERROR` is **`-DQB_REQUIRE_FEATURES=ON`**. This matters more than it looks: a test declared `qb_add_executable(REQUIRES quic)` is not merely skipped when the capability is off, it is never registered — so the only symptom of a QUIC-less runner is a `ctest` count that is quietly smaller. Configure CI with `-DQB_WITH_QUIC=ON -DQB_REQUIRE_FEATURES=ON`, and assert the registered-test count.
<!-- src: qb/cmake/qbOpenSSL.cmake:753-755 (qb_feature_degraded), qb/cmake/qbConfig.cmake:573-582 (WARNING unless QB_REQUIRE_FEATURES), qb/cmake/qbFunctions.cmake:415-419 (REQUIRES quic unregisters the target) -->

## Concepts

### Endpoint, backend, and stream session

Three types carry the model.

The **endpoint** (`qb::io::async::quic::endpoint`) is the reactor object. It owns the UDP socket, holds a `std::unique_ptr<qb::io::quic::backend>`, bridges the libev I/O watcher and **one** libev timer, flushes outbound packets, and dispatches backend events to virtual hooks. It is the only polymorphic class in `qb::io::async::quic` — it has a virtual destructor and virtual `dispatch(...)` overloads, while `stream`, `session_base`, `client`, `io_handler` and `stream_key` have none. (`qb::io::quic::backend` is polymorphic too, of course: it is the abstract engine contract described next.) The endpoint is **non-copyable and non-movable** — all four special member operations are deleted — so it must be held in place and cannot be relocated after construction.

Two things it does *not* do, both easy to attribute to it and both one layer down: it does not arm the handshake or idle timeouts — those are ngtcp2 settings and transport parameters written by the backend, and the endpoint's single timer is armed from whatever `backend::next_timeout()` reports; and it does not route by connection id — it hands **every** datagram to `_backend->on_udp_datagram(...)` unrouted, and the DCID lookup happens inside the native backend.
<!-- src: qb/src/qb/io/async/quic/endpoint.h:909-989 (the one timer, armed from next_timeout), :2713-2716 (every datagram goes to the backend unrouted); qb/src/qb/io/quic.cpp:1362-1367 (the server CID index lookup), :1707-1709 (handshake_timeout is an ngtcp2 setting), :1727-1729 (max_idle_timeout is a transport parameter) -->

The **backend** (`qb::io::quic::backend`) is the abstract engine contract: `configure`, `start_server`, `start_client`, `on_udp_datagram`, `on_timeout`, `next_timeout`, `wants_write`, `drain_packets`, `drain_events`, the stream and datagram mutators, and `current_stats`. Per-connection RTT and listener admission are optional capabilities with default implementations. The shipped implementation drives libngtcp2 plus OpenSSL and is obtained through `qb::io::quic::make_native_backend()`. Custom backends are possible by implementing the contract and passing the instance to the endpoint constructor or `set_backend(...)`.

<!-- src: qb/src/qb/io/quic/backend.h:79-167 -->

A direct driver of the native backend processes inbound datagrams, drains packets when
`wants_write()` indicates work, and then samples `next_timeout()` for a fresh timer deadline.
Readiness is conservative: a writer attempt can return no packet. Native `reset_stream` and
`stop_stream` mutations need an explicit packet drain, which the endpoint wrappers already provide.
Native `extend_stream_credit` updates the stream and connection offsets immediately and marks a
writer attempt due -- but for a stream this side opened one-way, which receives nothing: nothing is
credited and no attempt is due (3.4, Huly QB-1283). Direct callers must call `drain_packets()` to
generate its output. Sent counters and writer-generated events therefore advance at that drain,
rather than during the credit call.
When it reads, the endpoint dispatches the received events first, then generates and flushes the packets
the read left -- its acknowledgements, a handshake's flight, a CONNECTION_CLOSE --, refreshes its readiness and
arms its timer: what a handler sends leaves with them (3.4). Its statistics are read at the call:
`stats()` in a handler of a read's events counts what the read received, not yet what it writes. A handler
that closes the endpoint or a connection, fails its transport (a class's own `fail_transport()`), starts it again
(`connect()`, `listen()` after a close) or puts another backend in place has the read's packets written first --
over a backend `set_backend()` handed over too: nothing closes the socket or takes the backend away before them; on
a live endpoint that write is the old backend's last, a datagram the system refuses there dropped and the transport
the new backend starts on not failed for it --, and a `connected` the read completes is told once what the backend gives of them is written: the handshake's last
flight when the library gives it in that pass -- its pacer may hold it for a later pass of the endpoint (its timer),
as in 3.3.0 --, whatever the handler then asks of the backend.
A handler that calls the backend itself (`backend()`) acts before the rest of the read's packets: a
`backend()->close()` from the handler of any other event ends the connection with what the read owes unwritten --
its acknowledgements, a stream count raised, the answers to the peer's control frames, the data an acknowledgement it
read declared lost --, all of which the connection's close makes moot; the endpoint's own `close()` and
`close_connection()` write them first.
<!-- src: qb/src/qb/io/quic/backend.h:68-93; qb/src/qb/io/quic.cpp:879-912,609-617,619-705; qb/src/qb/io/async/quic/endpoint.h:1214-1272,1570-1601,2179-2203,2230-2306,2713-2752 -->

Receive counters and read callbacks update immediately. Sent-byte and sent-packet counters describe
encoded packets and advance during packet generation, before the endpoint attempts UDP transmission.
A `current_stats()` reading between receiving and draining can therefore precede generation of the
pending output. The endpoint's `stats()` reads the backend when it is called (3.4; 3.3.0 returned the copy of the
last drain): during a credit-only handler, `stats().packets_sent` and `bytes_sent` precede the deferred credit
encoding, which the batch's packet drain makes after the handlers.
<!-- src: qb/src/qb/io/quic/types.h:93-109; qb/src/qb/io/async/quic/endpoint.h:1096-1102,1214-1272,1315-1401,1837-1841 -->

A **stream session** (`qb::io::async::quic::client` / `detail::session_base`) is a logical, per-stream buffered session with its own protocol and in/out pipes. Unlike a TCP session, it is not a movable kernel socket. A TCP session owns one file descriptor and can be extracted and moved to another `io_handler`; a QUIC connection owns one UDP descriptor plus shared congestion, ACK/loss recovery, TLS, timer, and connection-id state for every stream it carries. Moving a single stream to another thread would split that shared state, so streams stay on the endpoint owner.

```mermaid
flowchart TB
    EP["async::quic::endpoint — reactor<br/>owns 1 UDP socket · 1 libev io watcher + 1 timer<br/>hands every datagram to the backend, dispatches its events"]
    EP -- owns --> BE["quic::backend (engine contract)<br/>make_native_backend() → libngtcp2 + OpenSSL<br/>routes by DCID · batches events into one vector"]
    IOH["io_handler — keys sessions by {connection_id, stream_id}<br/>inherited by server and connector, NOT by endpoint"]
    EP -- "server / connector also is-a" --> IOH
    IOH --> S1["stream session — own protocol + in/out pipes"]
    IOH --> S2["stream session"]
```
<!-- src: qb/src/qb/io/async/quic/io_handler.h:46-51 (stream_key), :159 (session_map_t); qb/src/qb/io/async/quic/server.h:15-17 (server inherits io_handler), qb/src/qb/io/async/quic/client.h:131-133 (connector does too) -->

All streams of a connection stay on the endpoint owner — a QUIC stream is not extracted to another listener the way a TCP session is.

**Dispatch is deliberately non-reentrant, and this is the property most likely to surprise a handler author.** A `send_stream_data` or `reset_stream` issued *from inside* a `dispatch(event::…)` handler re-enters `drain_backend_events`, which sets `_drain_events_again` and returns. `extend_stream_credit` sets that same flag directly. Freshly queued events are delivered after the current handler unwinds rather than nested inside it. The header calls the alternative "the root of a whole class of UAF / buffer-underflow bugs" — `event::stream_data::payload` is a `std::string_view` into the very vector a nested drain would be refilling. Calling the mutators from a handler is correct and supported; expecting their events *before* your handler returns is not.
<!-- src: qb/src/qb/io/async/quic/endpoint.h:1315-1330 (the guard), :1341-1400 (the re-drain), :1761-1764,2782-2784 (payload is a view into the event vector) -->

### Endpoint affinity

QUIC is not TCP with one descriptor per connection. A server endpoint owns one UDP descriptor and routes inbound datagrams to per-connection child backends by connection id. The threading model follows from that:

- A QUIC connection and all of its streams stay on the listener that owns the UDP socket.
- A QUIC stream is not extracted to another listener the way a TCP session is.
- Under `qb-core`, scale by running endpoints on separate ports or listeners, or by forwarding business work to worker actors through `qb` events that carry the connection and stream ids, then posting responses back to the actor that owns the endpoint.

The internal `connection_id` is a monotonically assigned `std::uint64_t`, not the on-wire connection id. `io_handler` — which `server` and `connector` inherit, and `endpoint` does **not** — keys stream sessions by the `{connection_id, stream_id}` pair, and caps how many it will admit: once `set_max_sessions(n)` sessions exist, registering a **new** pair returns `nullptr` (on the data path the facade resets that stream with code `1`), while a pair already admitted keeps resolving to its session — lowering the cap evicts and refuses nothing it holds. `session_count()` and `max_sessions()` observe it. The `on(StreamSession&)` creation hook runs once the session is in the registry and may remove it: registration then reports `nullptr` and the stream is refused the same way, and a session the hook installed under the same pair is the one returned. A hook that throws ends the new session (`disconnect_reason::handler_error`) and refuses that admission the same way, and the backend's batch goes on (Huly QB-1283). So does a session that cannot be made -- its constructor throws, no memory is left for it or for its place in the registry --, and one whose constructor ended its stream, its connection or its endpoint is not kept (3.4, Huly QB-1382). Refused at `stream_started`, a stream is not reset and its first data admits it again, as after a hook that removed it; refused on the data path, it is reset once, what its data carried is given back to the peer's credit, and it stays refused while our side still reads it (`__is_ended_stream__()`, below).
<!-- src: qb/src/qb/io/async/quic/io_handler.h:186-205 (the cap accessors), :2533-2583 (a hook that threw), :2596-2698 (the lookup precedes the ended streams and the cap), :2738-2772 (what the registry holds after the hook, or a hook that threw), :987-1008 (refused data reset, and given back); qb/src/qb/io/async/quic/server.h:73-83 (admitted at stream_started) -->

### The `use<>::quic` aliases

The declarative `qb::io::use<Derived>` helper exposes a `quic` group whose nested aliases attach QUIC behavior to a user class.

| Alias                          | Resolves to                                              |
| ------------------------------ | ------------------------------------------------------- |
| `use<D>::quic::session`        | `async::quic::client<D>` (stream session, no server)    |
| `use<D>::quic::stream_session` | `async::quic::client<D>` (same)                         |
| `use<D>::quic::client<Server>` | `async::quic::client<D, Server>`                        |
| `use<D>::quic::server<S>`      | `async::quic::server<D, S>`                             |
| `use<D>::quic::connector<S>`   | `async::quic::connector<D, S>` (`S` defaults to `void`) |
| `use<D>::quic::io_handler<S>`  | `async::quic::io_handler<D, S>`                         |
| `use<D>::quic::endpoint`       | `async::quic::endpoint`                                 |
| `use<D>::quic::stream`         | `async::quic::stream`                                   |

<!-- src: qb/src/qb/io/async.h:147-164 -->

A server derives from `server<Derived, StreamSession>`; a client that manages stream sessions derives from `connector<Derived, StreamSession>`; a client that handles events directly with no per-stream sessions derives from `connector<Derived>` (the `StreamSession=void` specialization). Application message callbacks remain ordinary `on(...)` methods. The QUIC facades dispatch the typed events below to matching `on(event::...)` overloads when the derived class declares them.

## Settings and timeouts

`qb::io::quic::settings` carries the connection-level configuration. The timeout fields are `qb::duration` (a `std::chrono::nanoseconds` span); the windows, limits, and batch sizes are `std::uint64_t`. The verified defaults are:

| Field                       | Type            | Default              |
| --------------------------- | --------------- | -------------------- |
| `handshake_timeout`         | `qb::duration`  | `seconds(10)`        |
| `idle_timeout`              | `qb::duration`  | `seconds(30)`        |
| `stream_recv_window`        | `std::uint64_t` | `1 MiB`              |
| `connection_recv_window`    | `std::uint64_t` | `16 MiB`             |
| `max_stream_data_bidi_local`| `std::uint64_t` | `1 MiB`              |
| `max_stream_data_bidi_remote`| `std::uint64_t`| `1 MiB`              |
| `max_stream_data_uni`       | `std::uint64_t` | `1 MiB`              |
| `max_streams_bidi`          | `std::uint64_t` | `100`                |
| `max_streams_uni`           | `std::uint64_t` | `100`                |
| `max_datagram_frame_size`   | `std::uint64_t` | `0` (datagrams off)  |
| `max_connections`           | `std::uint64_t` | `4096`               |
| `max_pending_stream_bytes`  | `std::uint64_t` | `16 MiB`             |
| `max_pending_stream_frames` | `std::uint64_t` | `4096`               |
| `max_pending_datagram_bytes`| `std::uint64_t` | `4 MiB`              |
| `max_pending_datagram_frames`| `std::uint64_t`| `1024`               |
| `udp_rx_batch_size`         | `std::uint64_t` | `256`                |
| `udp_tx_batch_size`         | `std::uint64_t` | `256`                |
| `enable_stateless_retry`    | `bool`          | `true`               |
| `enable_datagrams`          | `bool`          | `false`              |
| `enable_keylog`             | `bool`          | `false`              |

<!-- src: qb/src/qb/io/quic/types.h:63-84 -->

`handshake_timeout` bounds how long the QUIC/TLS handshake may take before failing, counted from the start of the connection; it maps to `ngtcp2_settings.handshake_timeout`. `idle_timeout` is the inactivity ceiling after which the connection closes with `disconnect_reason::idle_timeout`; it maps to the QUIC `max_idle_timeout` transport parameter. Both are converted to milliseconds and multiplied by `NGTCP2_MILLISECONDS` when the native settings are built, so any sub-millisecond precision is truncated.

<!-- src: qb/src/qb/io/quic.cpp:1707-1709 (handshake_timeout), :1727-1729 (max_idle_timeout) -->

Not every field is wired in the shipped backend. The verified enforcement points are:

- The transport-parameter fields (`max_stream_data_*`, `connection_recv_window` → `initial_max_data`, `max_streams_bidi`, `max_streams_uni`, `max_datagram_frame_size`) are written into the ngtcp2 transport parameters when the connection starts — `max_datagram_frame_size` only when `enable_datagrams` is set, otherwise the parameter goes on the wire as `0`. <!-- src: qb/src/qb/io/quic.cpp:1714-1731 (make_transport_params), :1731 (max_datagram_frame_size, gated on enable_datagrams) -->
- `max_pending_stream_bytes` / `max_pending_stream_frames` and `max_pending_datagram_bytes` / `max_pending_datagram_frames` are enforced inside the native backend; overrunning a pending queue closes the connection with `disconnect_reason::buffer_overflow`. A stream queue's overrun also tells the peer, with a transport CONNECTION_CLOSE carrying INTERNAL_ERROR (`0x1`), qb's own failure, never that enum's value (3.4, Huly QB-1275: the enum cast onto the wire went out as an application close with code `0`); a datagram queue's overrun tells the peer the same way (3.4, Huly QB-1283: it closed locally only, and the peer learnt of the end by its idle timeout). The two datagram bounds also hold for the DATAGRAMs received that no drain takes, which are dropped past them (below). <!-- src: qb/src/qb/io/quic.cpp:831-838, :996-1003 -->
- `udp_rx_batch_size` and `udp_tx_batch_size` are enforced by the endpoint's UDP read and write loops, not the backend; a value of `0` means an unbounded batch. <!-- src: qb/src/qb/io/async/quic/endpoint.h:1113 (udp_tx_batch_size), :2679 (udp_rx_batch_size) -->

`enable_stateless_retry` (default on) performs **address validation via Retry** (RFC 9000 §8.1): the server answers a first Initial with a Retry packet carrying an address-bound token and allocates **no** connection state (`send_retry(...); return;`). Only once the client re-sends its Initial echoing a token that passes `ngtcp2_crypto_verify_retry_token` does the server construct the child connection. This defends against off-path spoofed-Initial floods. The token also proves the client's address to ngtcp2, which then holds the handshake flight to its congestion window alone. With Retry off, an address that has not answered yet is sent at most three times the bytes it sent (RFC 9000 §8.1): a certificate chain longer than about 2 800 bytes for a client whose first flight is one datagram, 5 200 for one with a post-quantum key share, whose first flight is two, takes one more round trip. With Retry off, the server still sends one in one case (3.4): the first datagram it gets of a client is a later part of a first flight that takes several, the first lost or late. The client sends the whole flight again at once, with the token, instead of waiting a second for its probe. With Retry or without, a client that comes back from another address is sent there three times what came from there at most, until that address answers (RFC 9000 §9.3.1). (`ngtcp2_accept` itself runs on **both** datagrams — it is what parses the header so the token can be tested for absence in the first place.) <!-- src: qb/src/qb/io/quic.cpp:1471 (ngtcp2_accept), :1489 (tokenlen == 0), :1490-1491 (send_retry, no state), :1477-1481 (verify_retry_token), :1499-1506 (the child connection) -->

The tokens are keyed by a 32-byte secret the listener draws from the CSPRNG at its first Retry. A failed draw keeps no secret: that Initial is dropped — no Retry, no connection, since nothing could be minted or verified — and the next Initial (the client retransmits) draws again. A listener never mints or verifies tokens under a zeroed key.
<!-- src: qb/src/qb/io/quic.cpp:1211-1215 (ensure_retry_secret: ready only after a successful fill), :1226-1227 (the Initial dropped while it is missing) -->

The following fields are carried in the struct but have **no observed effect** in the shipped native backend, so do not rely on them: `stream_recv_window` is not read anywhere; `enable_keylog` has no TLS keylog wiring. Treat both as reserved until the backend implements them.

Apply settings through the constructor or `set_settings(...)` before `listen` / `connect`:

```cpp
qb::io::quic::settings cfg;
cfg.handshake_timeout = std::chrono::seconds(5);
cfg.idle_timeout      = std::chrono::seconds(20);
cfg.max_connections   = 1024;
endpoint.set_settings(cfg);
```

### Connection limit

`settings.max_connections` caps concurrent server connections; `0` means unlimited. When a server is at the cap, an over-limit new-connection datagram is **silently dropped**, not closed. Dropping rejects only that one new connection, keeps the listener up, and is repeatable; existing connections (matched by their destination connection id) are unaffected and a client may retry after a timeout. The drop is deliberate: queuing a close event on the parent listener would carry the listener's sentinel connection id `0`, which the endpoint interprets as "the listener itself closed", and that close is sticky — a single over-limit datagram would otherwise permanently shut the whole server down, turning a per-client limit into a full-server denial of service.

<!-- src: qb/src/qb/io/quic.cpp:1442-1458 -->

### Per-connection RTT and listener admission

`endpoint::smoothed_rtt(connection_id)` returns `std::optional<qb::duration>` for the named connection.
With id `0`, it selects the client's connection or a server's sole connected peer. An unavailable estimate,
unknown/closing peer, or an ambiguous server selection produces no value; a client whose peer closed keeps
its last estimate. The native backend reads that
connection's ngtcp2 estimate; the server statistic `current_stats().smoothed_rtt_us` remains the maximum
across its live children and is not substituted for a missing peer estimate. A server's `current_stats()` costs the
same whatever its number of connections and of closes listed: the listener keeps the sums and the largest RTT as each
connection changes, and a per-connection call finds a connection whose close is listed by a mark on it (3.4). Its
`next_timeout()` costs the same too, and a timer pass serves the connections due at its time only: each connection's
deadline is kept in a heap (3.4). The listener samples ngtcp2 after a batch of writes, the opening of a stream or
a timer call. A packet read, a credit, a reset or a stop that owes the connection a write leaves the sample to that write,
or to the first timer pass or `next_timeout()` before it. A drain visits connections with packets, events or a write
due. The packet drain also gives each connection due at its start one write attempt. If a send has already
produced packets and no write is due, the listener collects those packets without calling the writer again.
Bytes that wait for the peer's credit, the congestion window or
the pacing instant are not work: a read or the library's expiry makes the connection due. A due connection gets the
attempts of one loop pass's packet drains at most before the endpoint's timer serves it; while that timer retries after
a failed pass, the due connections are attempted at each drain (3.4). Each connection's events keep their order and the closes are told as before; no order is promised between
the events of different connections. Each connection's native backend object is a little over 2 KiB
on 64-bit Linux and Windows, some 640 bytes more than in 3.3.0 -- 200 of them the listener's own state, which every connection carries --. The growth is under 1 % of
what the heap holds for a handshaken connection on macOS (about 89 KB) (3.4).
<!-- src: qb/src/qb/io/async/quic/endpoint.h:1842-1846 (smoothed_rtt); qb/src/qb/io/quic.cpp:1091-1120 (aggregate and per-connection RTT), :619-664 (collecting packets and servicing due writes), :3022-3072 (refreshing the heaps) -->

`endpoint::set_accepting_connections(false)` asks a live listener to refuse new handshakes without closing
its established peers. Check the returned boolean: the native backend accepts this control only for a
started, non-closing server listener. Known destination connection IDs are routed before the admission
check. An admissible new Initial receives at most one stateless CONNECTION_REFUSED response, bounded by
the incoming datagram's byte size; malformed/unsupported input and crypto failures produce no response.
This branch creates no retained native child connection or TLS session, though packet and crypto work
may allocate transient storage. Passing `true` enables admission again.
<!-- src: qb/src/qb/io/async/quic/endpoint.h:1847-1851 (set_accepting_connections); qb/src/qb/io/quic.cpp:1123-1128 (capability check), :1255-1274 (stateless refusal), :1353-1373 (known-CID routing), :1437-1447 (cold admission/refusal) -->

`endpoint::peer_endpoint(connection_id)` returns `std::optional<qb::io::endpoint>`, the address and port of that
connection's peer, by the same rule for id 0 (Huly QB-1379). It is an address the peer has proven it receives at: the one
its handshake completed from, then, when the peer moves -- a client that changes network, a NAT that gives it another
port --, the new one once ngtcp2 has validated the path. Meanwhile it is still the previous one, so a datagram with a
forged source cannot change what a server counts or logs. No value before its handshake completes, once its close was
told -- a client's as a server's --, and from a backend that does not tell it (`do_peer_endpoint`).
<!-- src: qb/src/qb/io/async/quic/endpoint.h (peer_endpoint); qb/src/qb/io/quic/backend.h (peer_endpoint, do_peer_endpoint); qb/src/qb/io/quic.cpp (do_peer_endpoint, proven_addresses, path_validation_cb) -->

The backend capabilities have defaults: `smoothed_rtt` returns `nullopt`, `peer_endpoint` too,
`set_accepting_connections` returns `false` and `local_streams_left` returns no value -- this backend does not tell its credit, and tells no `stream_limit_raised` (Huly QB-1284). `local_streams_left`, `tells_received_stop_sending`, `peer_endpoint` and `started`, added in 3.4, are public and not virtual: a backend answers them by overriding the protected hooks `do_local_streams_left(connection_id, direction, backend_hook)`, `do_tells_received_stop_sending(backend_hook)`, `do_peer_endpoint(connection_id, backend_hook)` and `do_started(backend_hook)`, whose last parameter is a type 3.3 does not declare -- a function a backend written against 3.3 has under one of these names is never taken for the library's. Existing custom backend source can keep those defaults;
the caller must explicitly select its fallback when a capability is unavailable. An endpoint without a
backend creates none for these calls: `smoothed_rtt()` and `peer_endpoint()` return `nullopt`, `set_accepting_connections()` returns `false`, and `bidirectional_streams_left()` / `unidirectional_streams_left()` return 0 -- nothing can be opened --, not "no value". Rebuild custom backend
implementations and consumers for the extended vtable under the existing
[binary compatibility policy](../../VERSIONING.md#binary-compatibility).
<!-- src: qb/src/qb/io/quic/backend.h:109-167 (optional capabilities); qb/src/qb/io/quic.cpp:3707-3735 (default implementations); qb/src/qb/io/async/quic/endpoint.h:1842-1851 (no backend: the estimate and the admission), :2825-2830 (no backend: the credit) -->

### The stream limit this side opens to

QUIC's stream limit is cumulative: the peer sets how many streams of each direction this side may open over the
connection's life, and raises it with MAX_STREAMS as streams end (RFC 9000 section 4.6).
`endpoint::bidirectional_streams_left(connection_id = 0)` and `unidirectional_streams_left(connection_id = 0)` read what
is left, as a `std::optional<std::uint64_t>` (3.4, Huly QB-1284). They read 0 when the credit is spent, and 0 for a
connection that is not up: an endpoint with no backend, not started or whose transport failed, a connection this side
is closing, one whose peer's close was read, one that ended with no CONNECTION_CLOSE, an id that names no connection of
the endpoint, and a connection whose peer's transport parameters have not arrived. The value cannot tell those apart; 1
and more always come from a live connection. They read no value when the backend does not tell its credit, which is
the default of `backend::local_streams_left(connection_id, direction)`; qb's native backend always tells one, ngtcp2's
count.

`event::stream_limit_raised { connection_id; direction; limit; }` tells each raise with the new cumulative limit. A
backend that tells its credit tells it -- qb's native one: the limit the peer's transport parameters set, after
`connected`, then once per MAX_STREAMS that raises it -- and a backend that tells no credit tells no raise. It is queued
with the other events and told by the endpoint's drain, never from inside ngtcp2's callback. An
`open_bidirectional_stream()` past the limit throws `std::runtime_error` ("ngtcp2 stream open failed with -206",
ngtcp2's NGTCP2_ERR_STREAM_ID_BLOCKED) and opens nothing; the connection stays connected. A caller that may open past
the limit reads the credit first and waits for the raise when it reads 0, never when it reads no value.
<!-- src: qb/src/qb/io/async/quic/endpoint.h:2797-2830 (the credit), :1779-1780 (the raise told), :2019-2031 (the open's doc); qb/src/qb/io/async/quic/events.h:131-139 (stream_limit_raised); qb/src/qb/io/quic/backend.h:115-123 (local_streams_left); qb/src/qb/io/quic.cpp:2766-2786 (the native count), :2887-2893 (the raise queued), :3716-3719 (the default); qb/tests/io/system/quic/quic-endpoint-loop.cpp:775 (read, refused, raised), :865 (not up) -->

### Connection migration

QUIC connection migration is supported within the owning endpoint: a peer that changes its network path — a client whose NAT rebinds it to a new source port, or one that deliberately migrates — keeps its connection instead of being dropped. Two mechanisms cooperate:

- **Path rebind on send.** Outgoing packets are addressed to the peer's *current*, path-validated address that ngtcp2 writes back after each `writev`, not the address cached when the connection was accepted. Sending to the stale accept-time address would black-hole every packet and idle-time-out the connection.
  <!-- src: qb/src/qb/io/quic.cpp:1883-1892 (fill_packet_path), :1884-1885 (the rebind onto the path ngtcp2 wrote back) -->
- **Connection-id rotation.** When ngtcp2 issues fresh Source Connection IDs (which the peer may migrate onto), the server re-indexes the connection's current SCID set, so a later datagram carrying a rotated destination connection id still routes to the existing connection rather than being mistaken for a brand-new one.
  <!-- src: qb/src/qb/io/quic.cpp:496-503 (the per-datagram call), :1283-1347 (reconcile_server_cids), :1337-1346 (the set difference that retires and re-indexes) -->

Active migration is enabled at the transport-parameter level (`disable_active_migration = 0`). This is path migration *within* the one core that owns the endpoint; moving a connection across cores/threads is a separate concern (see [V1 limits](#v1-limits)).

<!-- src: qb/src/qb/io/quic.cpp:1732 -->

### TLS and hostname verification

`qb::io::quic::tls_config` carries `certificate_file`, `private_key_file`, `server_name`, and `verify_peer` (default `true`).

<!-- src: qb/src/qb/io/quic/types.h:86-91 -->

A server requires `certificate_file` and `private_key_file`. For a client, `verify_peer` validates the certificate chain against the system's authorities ([on Windows, those Windows trusts](./ssl_transport.md#the-systems-authorities-and-windows)), but chain validation alone accepts any CA-trusted certificate for any host. The backend binds OpenSSL hostname verification only when `verify_peer` is true **and** `server_name` is set: an IP literal through `X509_VERIFY_PARAM_set1_ip_asc`, any other name through `X509_VERIFY_PARAM_set1_host` (what `SSL_set1_host`, deprecated by OpenSSL 4.0, did), and a name OpenSSL refuses to install fails the handshake rather than leaving the chain check alone — OpenSSL 4.0 validates it (no single-character name, no label over 63 bytes, no trailing dot). **Every `connect` overload fills `server_name` from the URI host when it is empty** — the `tls_config` one included, since it takes its config by value and mutates the copy — so a hand-built `tls_config` still gets hostname verification. Use a URI with a host. If you override `server_name`, set it to the name you intend to verify.
<!-- src: qb/src/qb/io/async/quic/endpoint.h:2552-2553 (server_name filled when empty); qb/src/qb/io/quic.cpp:1654-1671 (X509_VERIFY_PARAM_set1_host gated on verify_peer + server_name, fail closed) -->

<!-- src: qb/src/qb/io/quic.cpp:1654-1671 -->

## Examples

A complete, runnable program lives in the corpus — `examples/02-io/12-quic.cpp`
(`qb-example-io-quic`, gated `REQUIRES quic`). It runs a server and a client on **one** listener,
completes a handshake with ALPN negotiated inside it, exchanges a bidirectional stream and a
datagram over the same connection, and then asserts the case this page's ALPN section describes:
a client offering an ALPN the server does not advertise is refused *inside* the handshake — the
peer reaches `closed`, the server's `on(connected)` never fires, and the listener keeps serving
its first connection. The snippets below are the same shapes, trimmed.

### Server

```cpp
// src: qb/tests/io/system/quic/quic-handshake.cpp:2122-2126 (stream session), :2133 (listen), :2402 (server) (shape)
#include <qb/io/async.h>

// The per-stream session: a buffered session with its own protocol pipe.
class StreamSession : public qb::io::use<StreamSession>::quic::session {
public:
    using Base = qb::io::use<StreamSession>::quic::session;
    using Base::Base;

    // Optional: declare a protocol with `using Protocol = ...;` and override
    // on(Protocol::message&&). Inbound stream bytes land in in(); writes go
    // through out() via publish()/operator<<.
};

class Server : public qb::io::use<Server>::quic::server<StreamSession> {
public:
    void on(qb::io::async::quic::event::connected const&) {}
    void on(qb::io::async::quic::event::stream_data const& ev) {
        // ev.payload is a borrowed std::string_view valid only for this call.
    }
    void on(qb::io::async::quic::event::connection_closed const&) {}
};

void run_server(Server& server) {
    server.listen(qb::io::uri{"quic://0.0.0.0:4433"},
                  "server.crt", "server.key");      // default ALPN: {"h3"}
}
```

`listen(bind_uri, cert_file, key_file, alpn_protocols = {"h3"})` binds the UDP socket, registers the I/O and timer watchers, configures the backend, starts the server role, and drains the first batch of packets. It returns `false` if the bind fails, or if the system refuses to make the socket non-blocking.

Both roles turn broadcast off on the socket they bind: `qb::io::udp::socket::init()` asks every socket it opens for it (`SO_BROADCAST`), and QUIC runs between two hosts. A client given a broadcast address therefore cannot start -- the system refuses its first datagram at once, and the endpoint delivers that close inside its own `connect()` --, where Linux, Windows and macOS sent its Initial to every host of the local network (3.4, Huly QB-1246). On macOS that send failed only when the interface it would leave by could not broadcast (`EADDRNOTAVAIL`, which XNU checks before `SO_BROADCAST`).

<!-- src: qb/src/qb/io/async/quic/endpoint.h:893-899 (configure_socket), :2481; qb/src/qb/io/udp/socket.cpp:277; qb/tests/io/system/quic/quic-handshake.cpp:2523-2552 -->

<!-- src: qb/src/qb/io/async/quic/endpoint.h:1946-1969,2466-2501,2529-2539 -->

### Client

```cpp
// src: qb/tests/io/system/quic/quic-handshake.cpp:2209-2215 (shape), :2411 (connector)
#include <qb/io/async.h>

class Client : public qb::io::use<Client>::quic::connector<StreamSession> {
public:
    using connector::connector;

    // The handshake has completed: NOW a stream can be opened. See the note below.
    void on(qb::io::async::quic::event::connected const &) {
        auto *stream = open_bidirectional_stream_session();
        if (!stream) // refused: the session cap, a constructor that threw, or the on(StreamSession&) hook removed it or threw
            return;
        *stream << std::string_view{"hello\n"};
        finish_stream_session(*stream);   // flush, then send FIN
    }

    void on(qb::io::async::quic::event::connection_closed const &) {}
};

void run_client(Client &client) {
    // connect() is ASYNCHRONOUS: it reaches state::connecting and returns.
    qb::io::quic::tls_config tls;
    tls.server_name = "example.org";  // certificate name, separate from routing
    client.connect(qb::io::uri{"quic://203.0.113.10:4433"}, std::move(tls));
}
```

The URI host passed to this low-level endpoint must be a numeric address: it is parsed with
`inet_pton` and no DNS lookup occurs here. Resolve a hostname asynchronously first, select an
address, and keep the original hostname in `tls.server_name` for certificate verification. The
documentation address above is a placeholder; replace it with the resolved peer address.

> **Do not open a stream before `event::connected`.** `connect()` returns as soon as the endpoint reaches `state::connecting`; the peer's `initial_max_streams_bidi` has not arrived yet, so `ngtcp2_conn_open_bidi_stream` answers `NGTCP2_ERR_STREAM_ID_BLOCKED` — and the backend turns **any** non-zero ngtcp2 return into `throw std::runtime_error("ngtcp2 stream open failed with …")`. Every stream-opening call site in the test suite opens only after reaching `connected`. Drive it from the `event::connected` hook, or pump the loop until the endpoint reports `connected` before opening.
> <!-- src: qb/src/qb/io/async/quic/endpoint.h:2490 (connect returns at state::connecting), :2033-2040 (open_bidirectional_stream); qb/src/qb/io/quic.cpp:809-810 (the throw); qb/tests/io/system/quic/quic-handshake.cpp:2173 (establish_loopback pumps to connected), :2179 (then opens) -->

`connect(remote_uri, alpn_protocols = {"h3"})`, its `tls_config` overload, and a third
`connect(uri, std::initializer_list<std::string>)` disambiguator all init and bind a local UDP
socket, configure the backend, start the client role, and move the endpoint to the `connecting`
state. That third overload is what makes `client.connect(uri, {"h3", "hq-interop"})` compile at
all — a braced list is otherwise ambiguous against the `tls_config` overload. ALPN entries must be
1 to 255 bytes long and at least one is required; otherwise the wire-ALPN builder throws
`std::invalid_argument`. A server that shares no ALPN with its client refuses it inside the handshake with the TLS alert `no_application_protocol`, which the client receives as a CONNECTION_CLOSE with CRYPTO_ERROR `0x178` (RFC 9001 §8.1); a client whose server selected none closes with the same alert, and each side reports `handshake_failed` -- a close whose peer sent a TLS alert reads so, with the code it sent (`0x178` here); an application close reads `application_close`, any other transport close `transport_error` (3.4, Huly QB-1275, QB-1284: the server answered without an ALPN, and the client closed with an application close, which a Handshake packet carries as APPLICATION_ERROR `0x0c`).

**Every** overload fills `tls.server_name` from the URI host when it is empty — including the
`tls_config` one, which takes its argument by value and mutates the copy. A hand-built
`tls_config` therefore still gets hostname verification when the URI supplies a host and verification is enabled. Check any explicit override for the correct name.

<!-- src: qb/src/qb/io/async/quic/endpoint.h:1971-1975 (the no-tls_config overload), :1991-1994 (the initializer_list disambiguator), :1996-2023 (the tls_config overload), :2552-2553 (server_name filled from the URI host) -->
<!-- src: qb/src/qb/io/quic.cpp:57-68 (make_wire_alpn), :60-61 (the 1..255 throw), :65-66 (the at-least-one throw), :200-211 (alpn_select_cb: no shared ALPN is a fatal alert), :2589-2594 (the client's check, the same alert), :1654-1671 (hostname verification) -->

After `close()` stops the UDP watcher and closes the socket, `connect()` or `listen()` refreshes a native backend the endpoint created itself. A backend supplied through the constructor or `set_backend(...)` stays under the caller's control. The program may start it itself, before it gives it or after: the endpoint's sends, credits, resets, stops, DATAGRAMs, opens and closes then reach it as they reach one the endpoint started, and its own `close()` closes it. A `server` serves it as one that listens, before any `listen()` of its own too: `server_role()` says so from its construction, where an endpoint class of one's own says it from its `listen()` on. A peer that connected before the server was given that backend is not one it told `connected`: an open names it by its id, and the backend answers. They reach none that nobody started: an open throws, and `flush_stream_session()` with something to send -- output, or the FIN owed by a session its protocol ended -- and `finish_stream_session()` answer `false`, the session keeping it; a flush with nothing to send answers as ever. The backend tells which it is (`backend::started()`, the hook `do_started()`: whether a start returned on it); one that does not tell is reached, as in 3.3.0, until it refuses a start of the endpoint's own. One given after a `close()` is served in the same way, and all that it says is told, even past a start of the endpoint's that failed on it; the one that was closed receives nothing past such a failure, until a start of the endpoint's returns. A start refused before it reached the backend -- an address that does not resolve, a socket the system refuses, no memory for the endpoint's watchers -- leaves the one given as it was: its sessions, what it has still to tell and the socket it is served by. One that does not tell is reached by the endpoint's `close()` before any start too: the `close()` of qb's native backend then tells nothing, nor does that of one that wraps it; the close that another one tells there is told to the program. One given after the transport failed is not reached before the endpoint's next start (3.4, Huly QB-1389). qb's native backend starts once -- a second `listen()` or `connect()` on it throws `std::logic_error`, the socket it bound closed again; attach a fresh one first. A start its own validation refused (an ALPN list, the server's TLS files) opened nothing and does not count: the backend can be started again. An endpoint's own backend whose start threw is replaced at the next `connect()` or `listen()`. A `connect()` or a `listen()` made while another start of the endpoint still runs -- from `backend_replaced` --, or under a `close()`, answers `false` and starts nothing: the program makes it once that call has returned. Replaced by `set_backend()` on a live endpoint, a backend's connections end with it, their closes untold; after a `close()`, a replacement or that refresh takes out what the old backend still holds, and each connection's close is told (below). Either way what named them is over (`transport_epoch()` moves), and qb's facades clear their stream sessions and ended streams at `backend_replaced`; an endpoint of one's own clears there what it built. On a live endpoint whoever calls `set_backend()` clears what was built on the old connections: an endpoint of one's own built on them -- qbm-http's HTTP/3 server and client -- is closed first. A session type of one's own that the application holds past its connection's end is the application's to drop: nothing tells it its stream is gone, and a flush of it acts on the stream of that id of whichever connection the id names then. A facade of one's own clears its registry at the listener's close and at `backend_replaced`, and tells its own handlers nothing of an event once `transport_epoch()` moved under it. The next connection binds the existing watcher to its new socket descriptor and starts it, so the listener receives packets from that attempt. `close()` does not arm the endpoint's timer on the way: it holds it aside while the backend closes, so an endpoint kept in static storage -- an HTTP/3 client, a server -- which its destructor closes after its thread's event loop, writes nothing into the loop that is gone (3.4, Huly QB-1246). The closes it makes are told before it returns -- from a handler, once that handler returned. When memory runs out under the drain that tells them, twice in a row, they are not lost: the endpoint's timer makes that drain again on its thread's live loop, after 1 ms and twice as long at each failure, 1024 ms at most, until every close is told, once (Huly QB-1284).
<!-- src: qb/src/qb/io/async/quic/endpoint.h:530-795,1885-1915,1946-1969,1996-2023,1885-1915,2230-2306,2402-2559,2566-2576,3296-3301; qb/tests/io/system/quic/quic-endpoint-loop.cpp:328-357 -->

### Streams and protocols

QUIC streams reuse the standard buffered-session conventions:

- received stream bytes append directly into `session.in()`;
- application writes go through `session.out()` via `publish` / `operator<<`;
- a `using Protocol = ...;` alias and `switch_protocol<...>(*this)` work exactly as in classic `async::io`;
- backend stream state is metadata only.

This keeps the invariant that the durable receive payload lives in `session.in()`, the durable transmit payload lives in `session.out()`, and the backend stream state is metadata.

<!-- src: qb/src/qb/io/async/quic/stream.h:173 (in), :177 (out), :259 (publish), :304 (switch_protocol) -->

For streams opened locally by the application, the endpoint or handler owns the drain because an individual QUIC stream has no fd watcher of its own:

```cpp
auto* stream = client.open_bidirectional_stream_session();
if (!stream)
    return; // refused: the session cap, a constructor that threw, or the creation hook removed it or threw
stream->publish(std::string_view{"hello\n"});
client.flush_stream_session(*stream);   // write pending output
client.finish_stream_session(*stream);  // flush, then send FIN
```

The same methods exist on servers with an explicit connection id:

```cpp
auto* stream = server.open_unidirectional_stream_session(connection_id);
if (!stream)
    return;
*stream << std::string_view{"event: ready\n"};
server.finish_stream_session(connection_id, stream->id());
```

<!-- src: qb/src/qb/io/async/quic/io_handler.h:4115-4200 (the connection-id-taking session overloads), :4129-4133 (open_unidirectional_stream_session), :4180-4189 (finish_stream_session) -->

A stream session that has ended -- its `disconnect()`, its write bound, a handler that threw (`disconnect_reason::handler_error`) -- is disposed of at its next hand-over: the `stream_data` dispatch it ended in, or a flush or a finish. What it still had queued is dropped and its stream is reset with code `1` -- never a FIN, which would tell the peer a truncated stream is whole -- and it is not told `on(event::eos)`. Its read bound ends it at once, disposed of before its stream is reset. One that ends outside a dispatch -- its own timer, a `disconnect()` made elsewhere -- waits for that hand-over. One that ends under a send of its hand-over -- a flush or a finish made outside a handler drains the endpoint's events as it sends, and the handler of an acknowledgement told there disconnects it, say -- ends as that send returns: what it was given to send meanwhile does not leave (Huly QB-1419). A session disposed of -- qb's buffered io base says it: a type of one's own that is not built on it is never said to be, and its output is handed over -- is never handed over again: a later flush or finish of it sends nothing, whatever its `is_connected()` says, and says so; one disposed of outside its end that the registry still holds -- a session with no server, or a type of one's own built on that base --, its stream unended, has that stream ended there, as a data event would end it: the session forgotten, the stream remembered as ended and reset with code `1` (finished when its FIN left) -- `flush_stream_session()` returns whether the session goes on, `finish_stream_session()` whether a FIN was sent, both `false` when there is something to send, a finish's FIN included, and the endpoint has no started backend to take it: the session keeps it -- and both keep the session alive across their hand-over, which a close its send delivers would otherwise free under the call. Such a flush says the session does not go on, and such a finish sends no FIN on the stream that closed. A session held past its registry's entry is treated by its stream: one whose stream is gone -- closed whole, its connection's sessions cleared, or, taken out, another session registered for it -- is neither reset nor finished, sends nothing more and takes nothing more (`publish()` returns `nullptr`, `operator<<` takes nothing), and leaves no mark. One that ends under its own read with its stream no longer its own is disposed of there, whatever it queued: no hand-over is its own any more. A close of one half -- the peer's reset of its own, a stop of our read -- leaves our sending half to the session's holder, which may answer, finish or reset it; the backend says which close is of one half (`event::stream_closed::one_half`): ngtcp2's whole close of a stream after any reset or stop reports `reset` too. A stream with one half of ours closes whole. The registry keeps, weakly, every session it lets go while that half is ours -- taken out by `unregisterSession()`, held past such a close -- and tells it when the stream closes whole; data for that stream admits no second session: dropped, given back, and the peer's half stopped at its first such data. One whose stream goes on is remembered as ended when it ends, its unread input given back, as one the registry holds, and a flush or a finish reads it as going on, whoever unregistered it. Every take-out is kept, whoever else holds the session. One that leaves its stream unended -- dropped by its holder, or disposed of outside its end -- is settled after the endpoint's next drain of its events -- a read, the timer, a call that sends, credits, resets or stops (its destruction is counted; qb's facades settle at `event::drained`, which no class can take from them, then tell it to the class -- its own work after a drain, sends included, goes in `on(event::drained)`: a send there drains again, and that drain tells it too --, and a facade of one's own calls `io_handler::__settle_taken_out_streams__()` after its own drains; a connection that sees no packet at all ends with its streams at its idle close): its stream is remembered as ended and reset -- finished instead when its FIN left: the peer's next data stops it --, and what its input held when it was last seen is given back, as at its whole close -- after the stream's reset or stop, never before. A registration of another session for its stream gives back what the one taken out owed, once the new one is registered. One FIN goes out per stream, whoever sends it -- the session's own `on(event::eos)` finishing it inside a finish, a handler under the FIN's send, a second finish: the FIN is counted before it is sent, and nothing the session writes after it leaves; a send the backend refuses -- a chunk, a FIN -- ends the session (`buffer_overflow`), disposed of and its stream reset there; a send throws only for a refusal -- what fails after the backend took the data is held by the endpoint and goes on from its outermost call: `publish()` and `operator<<` refuse it, and what reaches its output past them is dropped at its hand-over. A hand-over of the session that a handler under one of its own sends makes finds that chunk already out of the output: it is sent once. That state is carried by qb's own session base; a session type of one's own goes by the registry, its one FIN kept by the finishes on the stack. A server-associated session's `dispose()` hands it back itself: the registry forgets it alone, never a session it holds under the same ids by then (a reconnected connector's stream ids start again). A stream the transport closes -- the peer's reset, its full close -- forgets its session without telling it `on(event::disconnected)`, which is for an end the session or qb-io made: the endpoint's `on(event::stream_closed)` reports that one; what the session's input still held is given back (Huly QB-1283).

<!-- src: qb/src/qb/io/async/quic/io_handler.h:470-597 (drain_stream_output), :1595-1667,3342-3368 (the hand-over resets or finishes a disposed session), :846-885 (flush and finish, held, what they return), :722-726,1073-1133 (a close forgets the session) -->

The stream of a session that ended is remembered with how it ended (`__is_ended_stream__()`): what the backend still delivers for it is dropped -- never fed to a new session admitted mid-stream, never reset again, not handed to the endpoint's `on(event::stream_data)` -- and the data a session ended on is not handed to that hook either. So is a stream whose data an admission refused (the cap, a session that could not be made, a creation hook), reset once, and one whose session `open_*_stream_session()` could not register. Every byte dropped is given back to the peer's connection-level credit, and so are the input a session still held when it ended and the data no session took: received and never given back, each one shrank the connection's window for good. A stream whose session its own protocol ended -- our half finished, or one with no half of ours -- may still bring the peer's data: the first such data that does not end the peer's half stops the stream (`STOP_SENDING`, code `0`), once, so that it can close and its slot come back. The memory goes when our side no longer reads the stream -- its reset, its stop -- or when the stream fully closes; a `STOP_SENDING` close of a finished stream, which the peer's half outlives, stops our read first. A finished stream whose peer never sends again nor finishes its half stays remembered -- with its session when that session has no server (one with a server hands itself back at its end), which the session cap counts -- until it closes or its connection ends, as any stream a peer keeps open does: the idle timeout and `max_streams_bidi` bound such a peer. Which half of a stream is ours follows the endpoint's role (`server_role()`): a `connector` that listens reads a peer's unidirectional stream as a server does. An admission refused at `stream_started` resets nothing, and the stream's first data admits it again.

<!-- src: qb/src/qb/io/async/quic/io_handler.h:117-122 (how it ended), :685-699,947-1036 (the data path), :2284-2323 (dropped, given back, a finished stream stopped), :2273-2279 (only a stream we read is credited), :2391-2425 (a session's unread input), :1245-1442 (a read gives back what no session took), :722-726,1073-1133 (when it is forgotten), :622-632 (an open refused) -->

A session its own protocol ends -- `close_after_deliver()`, or a framing error (`disconnect_reason::protocol_error`) -- is the graceful end: what it published is delivered, it is told `on(event::eos)`, and its stream is finished with a FIN, never reset -- unless the stream has no half of ours to finish: a unidirectional stream the peer opened gets none. A framing error ends it the same way, so the peer cannot tell that FIN from a complete answer: what the session published before the error is all it gets. An `on(event::eos)` that throws there ends the session with `handler_error` and its stream is reset, as a throw in `on(eos)` aborts a TCP connection; a session that finishes itself from its own `on(event::eos)` is not told it again. With `disconnect()` an abort, it is the way to end a QUIC stream session after its answer.

<!-- src: qb/src/qb/io/async/quic/io_handler.h:832-845 (the halves of a stream), :2451-2487 (on(eos) contained, told once) -->

What an endpoint's own handler throws -- `on(event::stream_data)`, `on(event::connected)`, the close of a failed transport, ... -- is HELD, not thrown on at once: every event of the backend's batch is delivered -- but what a transport that failed under the batch leaves of it --, the closed connections are reaped, and the endpoint's call finishes its own work -- a `close()` stops its watchers and closes its socket, a hand-over releases the bytes it sent. Then the FIRST exception goes on, from the endpoint's outermost call only (`endpoint::call_scope`); a later one is logged with what threw it. What settles a stream as it closes -- the credit of what its session left unread, a reset, a stop -- is held the same way when the backend refuses it: the stream's mark leaves and its close is told, once (3.4, Huly QB-1399). A call of the program -- a send, a reset, a credit, a `poll()` -- hears it; a call a handler makes never does, nor one that a session's destructor makes while the endpoint lets that session go; under the loop the listener contains and logs it. A session that the program itself lets go, by `unregisterSession()` or `clearSessions()` outside any call of the endpoint, is another case: a call its destructor makes is the outermost one, and what a handler throws there comes out inside the destructor, which ends the process -- catch it in the destructor, or open a `call_scope` around the release. An actor that calls an endpoint can therefore hear there what an unrelated handler threw, and qb-core's fail-stop then stops its core: catch around that call when a handler of the endpoint can throw. A layer with work of its own after its calls of the endpoint opens a `call_scope` around them and finishes it after that work, as qbm-http's HTTP/3 connection does around the write offset it reports to nghttp3. `open_*_stream_session()` resets the stream it opened when no session is registered for it -- the cap, a session that could not be made, or a creation hook that removed it or threw -- and is a call of its own: what a handler under its hook's sends throws goes on once the registration is done, the session registered and its stream open; a `registerSession()` made outside any call is one too. `__admit_stream_data__()` and `__forget_stream__()` -- what a facade of one's own calls -- are each one call of the endpoint, and the reads a facade nests are each given back once. A transport that failed -- a datagram the system refused at once in a flush -- sends no probe and writes nothing after its close, a `close()` after it closes nothing of the backend again, nothing the backend reports after it is dispatched -- its close again, the rest of a batch's data, even once a `connect()` from its close's handler cleared the failure; likewise after a client's close the backend reported -- from whose handler a `connect()` binds again with no `close()` first: the socket that close left bound is released -- and after a backend replaced (`set_backend()`, a `close()` then `connect()` from a handler under a dispatch) --, an operation that began on the old connection acts on nothing of the next one: no mark, reset, stop, FIN, send or credit, and its event is not told (`transport_epoch()`); no stream is opened on it (`open_*_stream_session()` throws): its close is told once, and `stats()` counts no connection nor stream. What a stream owed -- what came, what its session held, what the read consumed -- is given back after its reset or stop, and also when they throw. A server's own close tells the close of every connection it ended -- the native backend reports them after the listener's, and qb's facades clear their whole registry at the listener's --, only of a connection told connected; what else that batch carries is dropped, and the endpoint stays closed. A `close()` made under a dispatch -- a route handler rotating the server's certificate -- leaves its closes to that dispatch's drain, and a `listen()` from the same handler comes before them: a `listen()` or `connect()` on a closed endpoint begins another generation. Each connection a server was told connected is told closed -- with its backend's close, or one made then with the listener's close's reason and code -- once the start's outcome is known: by the start itself with no drain on the stack, else by the drain under it, after its reap and its work after the drain too; before anything of the new generation, never under the handler that started again. The endpoint's own close -- a client's connection, a server's listener -- is superseded by the first backend start that returns, whose own failure a close told after it would read as, and told when none did -- the start returned false or threw before its backend started; what else the old backend held is dropped. Each start's closes come after those an older one left untold. A transport that fails while those closes wait queues its close behind them, as the endpoint's own -- a start from their handlers supersedes it --, and a drain run from a drain's reap or its work after it stops where they wait and leaves them to that drain; the epoch moves and the facades clear their sessions. A start from a close's handler whose transport fails before that handler returns -- its first datagram, or a send the handler makes right after, refused by the system: an address it cannot reach -- has its close told at the loop's next pass, never by the telling under way: a client that starts again from each close tries once a pass, whatever fails first, the loop's other watchers served between two attempts (3.4). Only that close waits -- any other, a class's own `fail_transport()` from a close's handler that started nothing among them, or one under a `close()` the handler makes, is told by the telling under way --, and a `close()` or a start made before that pass tells it: `close()` before it returns, a start once its outcome is known, the endpoint's own close superseded by a backend start that returns. A handler that starts again and then calls `close()` lets that close go with it: a program that does both from each close is told them one after another in the call that told the first, for as long as it goes on -- where 3.3.0 recursed. A `connect()` or `listen()` from a handler that the endpoint's own `close()` tells returns false -- nothing bound, nothing registered, the same `false` as a failed bind: a handler that must start again defers the start (`qb::io::async::defer()`) -- a call of its own, which runs once `close()` returned unless something under that close runs the loop (and not at all when no loop turn follows), checks the `false`, and must not outlive the endpoint: a `close()` is often the step before its destruction -- hold a `weak_ptr` (`weak_from_this()`), or, in an actor, send yourself an event. A close meant to stop the endpoint, a shutdown's or a destructor's, tells its handlers the same way: a handler that restarts must know which close it is under. Only that close refuses one: the start's own telling takes it, as a drain's does. `close()` and `close_connection()` act on the backend only once a start returned on it -- after a start that did not start, a fresh native backend told the close of a connection it never had --, as does every operation that addresses a connection, a send, a DATAGRAM, a credit, a reset or a stop; opening a stream before one throws. A client's own `close()` from a handler ends what its batch still carries, as a server's does. What the backend's own read or timeout throws -- an allocation building its packet -- is held, and the drains after it still run, the timer re-armed. A packet drain that throws -- an allocation building a packet -- arms the timer all the same, what it queued leaving at the next writable event, as do what the backend still wants to write and a credit it owes at the first failure of a streak -- a failure that follows a failure is left to the timer, armed no later than a backoff from 1 ms doubling to 1024 ms, and a new backend's first failure is a first --, and is held: the call's event drain still runs -- a `close()` tells what it closed, takes the packets of the backend it closed once more, unflushed, and holds what the backend's own close throws, as `close_connection()` does. The native backend leaves a failed drain's attempt due, makes a close's event before it writes its CONNECTION_CLOSE -- every close is told whatever its write meets, and one whose event cannot be made closes all the same, its event made again after it --, closes every connection of a server past one whose close failed, takes a connection's events whole or gives them back, parks a stream's chunks for credit whole or not at all, reports a queued close as due at once until it is drained, then no deadline, closes on a read's fatal error whatever its close's allocations meet, and keeps a close whose event could not be made -- one queued straight from a read in CLOSING or DRAINING, an idle expiry or a fatal write too --, its text cut to 96 bytes at a UTF-8 sequence's start, due at once, a listener's too, and told with its own reason by the next drain or by whoever closes after it -- a `close()` under a failure that lasts through it is told by the endpoint's timer, with no further call of the program. A DATAGRAM its configuration refuses closes the connection on the wire with a transport INTERNAL_ERROR, as a stream's queue limit does; a fatal packet write closes it on the wire too -- INTERNAL_ERROR for an allocation, a qb callback's failure or a TLS failure that raised no alert, CRYPTO_ERROR with the alert where one was raised, else the code ngtcp2 infers; none before a client's first packet or with the packet numbers spent, the close told all the same; a credit of a stream it opened one-way credits nothing; a listener's timeout serves every connection past one that threw. A start whose first flush threw has started: `listen()` and `connect()` answer true, the failure is logged, and the loop makes that flush again; the connection goes on, its end told as any other. A client's failed read fails its transport, as a failed write does, once what was read before it is drained. The read takes the largest UDP payload -- 65527 bytes, an IPv6 datagram's --, and on Windows what a read reports of one datagram (WSAEMSGSIZE, the ICMP reports WSAECONNRESET and WSAENETRESET) drops that datagram, never a client's transport. A close writes once more what its first write left unsent -- its CONNECTION_CLOSE behind the write budget or an EAGAIN --, as does a start after a close the backend reported; a peer that refuses its own costs the others nothing, and a datagram refused for its own size costs nothing but itself. A client whose close was told drops what the system refuses of what its close left -- never failing a transport whose close was told: a failed read releases it, nothing told again --, and its timer serves no deadline of that backend -- after an idle close ngtcp2's expiry stays in the past; one put in place since is served, while the socket that close left keeps its rules until it closes -- or until a `set_backend()` writes what the close left and hands the socket to the new backend, whose failures are then told. A timer pass that held a failure and left the backend's deadline in the past is tried again no sooner than a backoff and no later: at the instant it set, whoever arms the timer -- a busy connection's reads put it off for ever when each arm counted from now. A call that addresses a connection, at the top level too, drains what the backend queued before it failed -- a queue limit's close -- then lets the failure go on; events a failed drain gave back are drained again no later than a backoff, or the failing pass's when later, and under `close()` once more before it returns.

<!-- src: qb/src/qb/io/async/quic/endpoint.h:395-451 (call_scope), :454-477 (held, a later one logged), :1214-1269,1315-1425 (the drain holds every dispatch, a call's packet drain too), :2230-2306 (close always ends), :320-345,1061-1083,2332-2365 (a restart from a close) -->

On a server the defaulted `connection_id = 0` means the sole connected peer: the stream handle and its session carry
that peer's real connection id, so the later flush, FIN and single-argument sends reach it. Opening with `0` throws
`std::runtime_error` when the server has no connected peer or several — name the connection then, from
`event::connected::connection_id`. A send, reset, stop, credit or close addressed to `0` with no sole peer reaches no
connection, exactly like one addressed to a connection that has closed. An open names its connection the same way
(3.4, Huly QB-1284): a server opens on a peer it told `connected` and has not told closed -- inert once that
connection is closing or draining, nothing of the stream written --, and any other id throws "Cannot open a QUIC
stream on an unknown connection"; the stream is opened on no other connection, where 3.3.0's native backend, holding
one connection, opened it there. On a client an id is 0 or its connection's own: with qb's native backend any other
names nothing -- the open throws the same; a send, a DATAGRAM, a reset, a stop, a credit and `close_connection()` act
on nothing, where 3.3.0 acted on the client's one connection. The endpoint checks a server's ids only: a backend of
your own checks a client's itself.
<!-- src: qb/src/qb/io/async/quic/endpoint.h:523-527 (connection_for), :2761-2778 (open_stream resolves, throws, or opens on the peer it names), :1699-1755 (the connected peers follow connected / connection_closed), :2019-2031 (which id an open takes); qb/src/qb/io/quic.cpp:799-808 (the native open), :1147-1153 (a client's id) -->

A server's peer is one of its peers from its `connected` to its `connection_closed`. In one drain, qb's native backend
tells a server's events in this order: connection `0`'s close first when the server's `close()` closed it, then every
other event -- each connection's in its own order --, then the peers' closes, last and in the order of their ids (3.4,
Huly QB-1284; 3.3.0 told them in its hash table's order). A peer whose handshake completes in the drain where another
peer closes is therefore told `connected` while that other peer is still listed: in that handler `0` names no sole
peer -- `open_bidirectional_stream()` and `open_unidirectional_stream()` throw, and `send_stream_data(stream, data)`,
`send_datagram(data)` and `close_connection(0)` reach no connection. Name the peer by the id its `connected` carries.
A failed transport's closes are the endpoint's own, in the order `event::connection_closed` says: the peers', then
connection `0`'s.
<!-- src: qb/src/qb/io/quic.cpp:708-795 (the order of a server's drain), qb/src/qb/io/async/quic/endpoint.h:523-527 (connection 0 names the sole peer) -->

## Lifecycle events

The endpoint dispatches its typed events to derived `on(event::...)` overloads. All live in `qb::io::async::quic::event`.

| Event                 | Key fields                                               |
| --------------------- | -------------------------------------------------------- |
| `connected`           | `connection_id`, `negotiated_alpn`                       |
| `connection_closed`   | `connection_id`, `reason`, `error_code`, `reason_phrase`, `code_space` |
| `stream_started`      | `connection_id`, `id`, `direction`, `origin`             |
| `stream_data`         | `connection_id`, `id`, `payload`, `fin`                  |
| `stream_data_acked`   | `connection_id`, `id`, `bytes`                           |
| `stream_closed`       | `connection_id`, `id`, `reason`, `error_code`            |
| `datagram`            | `connection_id`, `payload`                               |
| `stream_limit_raised` | `connection_id`, `direction`, `limit`                    |
| `peer_stop_sending`   | `connection_id`, `id`, `error_code`                      |
| `drained`             | none: the endpoint's events are drained                  |

<!-- src: qb/src/qb/io/async/quic/events.h:30-152 -->

`drained` ends each drain of the endpoint's events -- after a read, the timer, a call that sends, credits, resets or stops --, once the facade settled what its sessions left (3.4, Huly QB-1283): the place of a class's work after a drain, sends included. What is no event of `event`: `qb::io::async::quic::backend_replaced`, for `endpoint::dispatch(backend_replaced const &) noexcept` alone, which a class derived from the endpoint itself overrides to clear what it keeps per connection id; qb's facades clear their sessions there, and no `on()` is told it.

The peer's STOP_SENDING for a stream is told when it is received, with the code the frame carried (3.4, Huly QB-1284): `peer_stop_sending`, a fact of its own -- `stream_closed` tells nothing of it. Nothing of the stream ends there: it stays open, its session registered, and on a bidirectional stream the peer's data still arrives; ngtcp2 answers with RESET_STREAM -- unless every byte this side sent on the stream and its FIN were acknowledged already --, and what this side sends on the stream from then on is dropped for that stream alone, the connection untouched -- a facade can stop the work that feeds the stream. Its whole close is told as ever, `stream_closed` `reset`, with the stop's code unless a reset or a stop of the stream set one before (ngtcp2 keeps the first). A backend tells it when `backend::tells_received_stop_sending()` says so: the native backend when qb was compiled against the headers of ngtcp2 1.24.0 or later -- the answer is fixed at qb's build -- a newer libngtcp2 loaded changes nothing, and one that predates the struct versions those headers pass (1.23 and older, for 1.24 headers) stops the process at its first connection --; built against older headers, the peer's stop is known only at the stream's close. The facades forward it to an `on(event::peer_stop_sending const &)` the program declares; a program that declares none is told nothing. This side's own stop of its reading (`stop_stream()`) is told once, at the call -- `stream_closed` `stop_sending`, `one_half` --, and a stream this side reset (`reset_stream()`) is told its whole close at the call and nothing more (3.3.0 told a stop twice, and a reset's close was followed by a stop, the peer's answering reset and a second close).

`reason` on `connection_closed` is a `qb::io::quic::disconnect_reason` (`idle_timeout`, `handshake_failed`, `stateless_retry_failed`, `transport_error`, `application_close`, and others). `reason` on `stream_closed` is a `qb::io::quic::stream_close_reason` that distinguishes normal finish from `reset`, `stop_sending`, `flow_control_error`, and `connection_closed`. `reset_stream(...)` maps to an abrupt stream shutdown; `stop_stream(...)` maps to the QUIC read-side stop-sending path.

A close the peer sent is told as it sent it (3.4, Huly QB-1284): `reason` is `application_close` for an application close, `handshake_failed` for a TLS alert (a transport close in CRYPTO_ERROR's range, RFC 9001 §4.8), `transport_error` for any other transport close; `error_code` is the code the peer sent -- its application error code, or the QUIC transport error code, CRYPTO_ERROR plus the alert for an alert --; and `reason_phrase` is its reason when that is text -- UTF-8 with no control character, at most the 1024 bytes ngtcp2 keeps, a character that bound cuts left out -- else "QUIC connection close received". A reason that is not text is not told. Until 3.4 every received close was told code 0 and that constant, and a transport close `application_close`. `code_space` (3.4) says what `error_code` is a code of -- read it before the number: `peer_transport` (a QUIC transport error code) and `peer_application` (the peer application's code), the two spaces of RFC 9000 section 19.19; `local_transport` and `local_application`, the same two of a close this side made -- the code it gave, told when its CONNECTION_CLOSE was written: inside the handshake an application close goes as the transport's APPLICATION_ERROR (0x0c, RFC 9000 section 10.2.3), which the peer reads in its transport space, while this side keeps telling the application's code; `system`, this side's socket failed (errno, Winsock's on Windows: a failed read or write, the loop's kill); `none`, no space told (a code 0 -- none exchanged --, or a number only a backend that tells no space can read). `transport_error` is told for a peer's transport close, for this side's own and for its failed socket alike: the space tells them apart. A transport close this side writes for a failure ngtcp2 reported carries CRYPTO_ERROR plus the alert when its TLS stack raised one, INTERNAL_ERROR (`0x1`) for a failure of the TLS stack or of qb's own with no alert, and otherwise the code ngtcp2 infers from its error; ngtcp2's own error is said in `reason_phrase`, after the reason, never in `error_code`.
<!-- src: qb/src/qb/io/quic.cpp:527-529 (a read in DRAINING tells the received close), :3960-3966 (received_close_reason), :3977 (text_length), :4007-4011 (received_close_phrase); a close of this side: :2075-2086 (the phrase and the code), :2701-2709 (local_failure_error) -->

When ngtcp2 finally closes a stream, the close is `finished` only if no application error code was ever set on it: a stream reset or stopped by either side closes as `reset`, carrying that code, and `0` is a valid reset code like any other. Only a `finished` close whose read half never received a FIN delivers a synthesised one, as a last empty `stream_data` with `fin` set.
<!-- src: qb/src/qb/io/quic.cpp:2485 (the error-code flag), :2490-2500 (the FIN only a clean close synthesises), :2507-2509 (reset or finished) -->

Stopping only the read side leaves the bidirectional stream's write side active. The native backend retains unacknowledged output for retransmission until ACK or full stream close, even when the peer resets its own write side. Use `reset_stream(...)` when both halves must stop and pending output may be discarded.

<!-- src: qb/src/qb/io/quic/types.h:18-57 -->

Server-side and client-side close semantics differ. A `connection_closed` carrying connection id `0` (or any client) sets the endpoint's `_open` flag to false, which means the whole endpoint is down. For a server child connection it only downgrades the endpoint state to `listening` or `connected` and keeps the listener open.

<!-- src: qb/src/qb/io/async/quic/endpoint.h:1720-1755 -->

The event loop's kill of the endpoint's watcher -- a socket its backend cannot watch (epoll's watch limit or ENOMEM, kqueue's registration error, select or poll out of memory) or finds closed: `fd_kill()` stops the watcher, then feeds it EV_ERROR, EV_READ and EV_WRITE -- fails the transport (3.4, Huly QB-1284; 3.3.0 read it as readiness, its watcher never started again, and the endpoint went deaf until each connection's idle timeout, nobody told). The close carries `transport_error`, the error asking the socket answers -- ENOMEM for one still valid, EBADF for one gone (WSAENOBUFS, WSAENOTSOCK) -- and the phrase "the QUIC endpoint's UDP socket was refused by its event loop". A client is told its connection's close, once. A server tells each connected peer's close first, in ascending connection ID order, each once -- a facade clears that peer's sessions before telling it, as for any connection's end --, then its own (connection `0`), once, which finds no session left. A handler that closes the endpoint under those closes is told the rest; one that listens again supersedes the listener's close, as any start after a close does: it hears the remaining peers' closes, not connection `0`'s. What was queued to write is dropped. The backend keeps its connections until the next `listen()` or `connect()` -- which replaces a native backend the endpoint made itself, freeing them -- or the endpoint's destruction.
<!-- src: qb/src/qb/io/async/quic/endpoint.h:2673-2675 (the kill read first), :3203-3244 (fail_on_the_loops_kill, each peer's close queued); qb/src/qb/io/async/listener.h:2651-2655 (killed_by_its_loop) -->

The kill is one of the ways a server's generation of connections ends; `event::connection_closed`'s doc lists them (3.4, Huly QB-1284). A transport that fails -- the loop's kill, a class's own `fail_transport()` -- tells each peer it told `connected` and has not told closed its close, in the order of their ids, then connection `0`'s. `close()` on a backend a start returned on tells connection `0`'s first, then each peer's. A restart -- `listen()` or `connect()` after a close -- tells each peer still listed its close before the next generation's first `connected`. Two ends are not told: a backend replaced on a live endpoint (`set_backend()`), and `close()` on a backend handed over started, which is the caller's to close; `backend_replaced` at the next start is their end, where a facade clears what it keeps per connection id. Every close is told under a drain, its hooks after it, and nothing of a connection is told after its close.
<!-- src: qb/src/qb/io/async/quic/events.h:35-53 (the ends of a server's generation) -->

> **Borrowed payloads.** The `payload` on `event::stream_data` and `event::datagram` is a `std::string_view` into the backend's drain buffer. It is valid only for the duration of the dispatch call. Copy the bytes if you need to retain them.

<!-- src: qb/src/qb/io/async/quic/endpoint.h:1761-1764,2782-2784, :1776-1778 (payload string_view over the drain buffer) -->

## Flow control and datagrams

The QUIC layer separates UDP packet RX/TX budgets, per-stream read and write limits, stream credit updates, connection flow control, congestion and loss handled by the backend, and application pending output in `qb` pipes. Credit is extended for the bytes actually consumed, and for the bytes no one will read — and if you build on `server` or `connector`, **that happens for you**: the facade extends credit by exactly the bytes the protocol took out of `in()`, and gives back what a session that ended left in its input, what an admission refused, and what still comes for a stream whose session ended. You call `extend_stream_credit` by hand only on the raw `endpoint` path.

The stream-count quotas are separate from byte credit. `max_streams_bidi` and `max_streams_uni` cap peer-initiated streams open at once. For a peer stream delivered through `stream_open_cb`, the native backend marks it and grants one more stream of the same direction on close. Ngtcp2 already renews the quota for implicitly opened streams, so the backend leaves those to it; locally initiated closes do not grant the peer a slot. A server configured with one remote unidirectional slot accepts four such streams in sequence on the same connection once each prior stream has closed.
<!-- src: qb/src/qb/io/quic.cpp:1725-1726,2456-2484; qb/tests/io/system/quic/quic-endpoint-loop.cpp:397-438 -->

Inbound credit must be flushed so the generated `MAX_STREAM_DATA` / `MAX_DATA` frames reach the peer.
`extend_stream_credit(...)` updates the backend immediately. Outside event dispatch, the endpoint
drains packets and events before returning. Inside dispatch, it waits until the current batch of
handlers has unwound, then drains the accumulated credit and any events packet generation produced
before reaping closed connections. A send, reset, stop, datagram or close still drains synchronously
and can flush credit accumulated so far; later credit in the batch needs its own final drain.

The endpoint holds the first exception a handler throws, finishes the batch, then lets it go on. If the
packet drain itself throws before credit is flushed, the endpoint retains the pending credit obligation
for the attached backend and arms a writable retry while the socket remains open.
Replacing the backend clears the old obligation. Nothing guarantees progress under persistent memory
exhaustion.

A server lists a peer before it tells it `connected`. When the system refuses the memory for that, no handler
runs for the peer yet: its `connected` and every event behind it, the other connections' too, are kept, the
failure goes on from the call, and a later drain -- the timer's at the latest -- tells them from that event on,
each once. Until then the endpoint takes no other event from its backend. A `close()` does not wait: it skips
the peer it cannot list and tells the closes.

<!-- src: qb/src/qb/io/async/quic/endpoint.h:2076-2113,1315-1425 (extend_stream_credit + batch drain), :1178-1210,1214-1246,1300-1303 (credit retry), :622-795,1885-1915 (backend replacement); qb/src/qb/io/async/quic/io_handler.h:1245-1442 (automatic credit), :2273-2276 (what no one will read), qb/src/qb/io/async/quic/server.h:86-93 (the server facade wires it) -->

Outbound, the writer offers ngtcp2 the oldest chunk of a stream that may take data, then the queued
DATAGRAMs, then control frames alone. A stream ngtcp2 refuses for lack of its own credit is set aside
with its later chunks, in order, until the peer's `MAX_STREAM_DATA` raises it (ngtcp2's
`extend_max_stream_data` callback): the next stream and the DATAGRAMs do not wait behind it. When the
connection's own credit is spent, no stream can send until `MAX_DATA`, but DATAGRAMs — never flow
controlled — and control frames still go out. Data the transport refused (credit, congestion window,
pacing) never makes the backend report `wants_write()`: the next attempt is due after a read, a credit
grant or the timer, so an endpoint whose only queued data is refused keeps no `EV_WRITE` armed and
makes no writer attempt on an idle pass.
<!-- src: qb/src/qb/io/quic.cpp:1921-1933 (the order: stream chunk, DATAGRAM, control), :1981-1994 (spent connection credit), :1996-2001 (a stream refused for its own credit), :2449-2454 (extend_max_stream_data_cb), :609-617 (wants_write); qb/tests/io/system/quic/quic-endpoint-loop.cpp:451-489 (no writer attempt on idle passes) -->

QUIC DATAGRAMs are off by default: `settings.enable_datagrams` is `false` and `max_datagram_frame_size` is `0`. Calling `send_datagram(...)` while datagrams are disabled does not silently no-op — the native backend queues a `connection_closed` event with `disconnect_reason::protocol_error` and the reason phrase `QUIC DATAGRAM is not enabled`. Enable datagrams (`settings.enable_datagrams = true` plus a non-zero `max_datagram_frame_size`) before sending. A payload that exceeds `max_datagram_frame_size`, or that overflows the `max_pending_datagram_bytes` / `max_pending_datagram_frames` queue, resolves as `disconnect_reason::buffer_overflow` instead. An empty payload, or a send issued while the connection is closing, is dropped without error. What fails once the backend took a DATAGRAM -- its drain, an allocation -- is logged by the native backend and held by the endpoint: it goes on from the outermost call, the send's own at the top level; a layer that must tell it from a refusal opens a `call_scope` around the send.

A DATAGRAM received is told by the drain that ends the read. When that drain takes no event -- a server that has no memory to list a peer, above --, or when a program drives a native backend itself and does not drain it, the DATAGRAMs of a connection wait in the backend: all those that come within `udp_rx_batch_size` packets of the first, as many as one read of the endpoint takes, and after them only while fewer than `max_pending_datagram_frames` wait and their octets stay within `max_pending_datagram_bytes`. Any other is dropped, as RFC 9221 §5.3 lets a receiver do: it is acknowledged to its sender, and `stats().datagrams_received` does not count it. A bound of `0` is none, and a `udp_rx_batch_size` of `0` sets none either. These bounds are each connection's: a listener that is refused memory while it gathers the events of its connections keeps those it has gathered for its next drain, in a list that has no bound of its own (3.4, Huly QB-1400).

Two precisions on that paragraph, both worth knowing before you debug a datagram problem. **The per-payload size check is itself gated on `max_datagram_frame_size > 0`**, so `enable_datagrams = true` with the size left at its `0` default gives you no ceiling at this layer at all. And **every datagram-path refusal closes the connection on the wire**, as the stream path's queue limits do (`quic.cpp:831-838`): `close_on_local_failure()` writes a transport INTERNAL_ERROR, so your endpoint sees `connection_closed` and the peer is told (`quic.cpp:2231-2233`). Until 3.4 the datagram path queued the close alone, nothing went on the wire, and the peer learnt of the end by its idle timeout (Huly QB-1283).

<!-- src: qb/src/qb/io/quic/types.h:73 (max_datagram_frame_size), :82 (enable_datagrams) -->
<!-- src: qb/src/qb/io/quic.cpp:976-1011 (the datagram send path), :992 (the size check is gated on max_datagram_frame_size > 0), :993 (the payload's refusal, closed on the wire), :831-838 (the stream path's), :2231-2233 (close_on_local_failure) -->

A stream-session read-buffer overflow is fatal to the stream. Appending past `max_read_buffer_size` ends the session (`buffer_overflow`): it is disposed of -- told `on(event::disconnected)` -- and the `server` / `connector` facade resets its stream with error code `1`, giving back what the session's input held and what the data carried. A growth the system refuses under that bound ends the session and its stream the same way, with no reason and the error `ENOMEM` (`WSAENOBUFS` on Windows) in `event::disconnected::error_code`, as on [a stream transport](./transports.md) (3.4, Huly QB-1397: that data was lost with its credit, and the session went on without it). Publishing past `max_write_buffer_size` returns `nullptr` and ends the session with the same reason; it is not on the read path, and its stream is reset at the session's next hand-over -- the dispatch it published in, a flush, a finish. Both limits are per session and settable with `set_max_read_buffer_size` / `set_max_write_buffer_size`.

<!-- src: qb/src/qb/io/async/quic/stream.h:235-248 (append overflow), :265-269 (publish overflow), :198-205 (the setters) -->
<!-- src: qb/src/qb/io/async/quic/io_handler.h:1325-1331 (the read bound ends it, its input given back), :994-1004 (the facade resets the stream, the data given back) -->

## Pitfalls

- **The endpoint cannot be moved.** All copy and move operations are deleted. Construct it in place and hold it by pointer or reference; never store it in a container that relocates its elements.
  <!-- src: qb/src/qb/io/async/quic/endpoint.h:1796-1799 -->
- **The endpoint is destroyed from outside its own frames** (3.4, Huly QB-1284). The code of the program the endpoint runs -- a handler, a hook, a stream session's callback or destructor -- runs under a frame of the endpoint that ends where that code returns. Destroyed under one, the endpoint is not read again: the frame stops the process when control returns to it, with one line on stderr and then `std::terminate()`, in every build; in 3.3.0 that frame read the freed endpoint. A frame that never returns stops nothing: `std::exit()` from a handler exits as it was asked to. A handler that ends its endpoint's life hands it over instead: `qb::io::async::defer([doomed = std::shared_ptr<Endpoint>(std::move(owned))] {})` destroys it at the end of the loop's turn, or the program holds it by a `std::shared_ptr` that one holder keeps across the dispatch. A class derived from the endpoint that runs the program's code and then reads its own state takes an `endpoint::handler_frame` around that call, or documents that its instances are never destroyed from that code. A `handler_frame` spans no suspension: end it before a `co_await`, or keep the endpoint alive until the coroutine has resumed past it.
  <!-- src: qb/src/qb/io/async/quic/endpoint.h:1800-1810 (the destructor marks its frames), :2836-2881 (the rule, handler_frame); qb/src/qb/io/async/listener.cpp:235-265 (the line, then std::terminate); qb/tests/io/system/quic/quic-endpoint-static-exit.cpp:411 (an exit from a handler) -->
- **Native QUIC requires a backend.** `ensure_backend()` throws `std::runtime_error` when no backend is installed and native QUIC is unavailable; an injected backend is accepted. It is called by `listen` and the `connect` overloads. Before a start of the endpoint returned -- no backend, or one no such start returned on -- `send_stream_data`, `send_datagram`, `extend_stream_credit`, `reset_stream`, `stop_stream` and `close_connection` return without work and make no backend, and `open_bidirectional_stream` / `open_unidirectional_stream` throw `std::runtime_error`. `close()` is different: it still stops its watchers, closes an open socket and marks the endpoint closed; only backend shutdown is conditional. Guard native use with `available()` or `QB_HAS_QUIC` rather than relying on a throw.
  <!-- src: qb/src/qb/io/async/quic/endpoint.h:530-539 (ensure_backend), :2076-2080 (extend_stream_credit no-op), :2179-2186 (close_connection no-op), :2230-2306,2566-2576 (close cleanup) -->
  <!-- src: qb/src/qb/io/quic.cpp:3752-3761 -->
- **Borrowed event payloads do not outlive the dispatch.** Copy `event::stream_data.payload` / `event::datagram.payload` before returning from the handler.
- **Do not open a stream before `event::connected`.** `connect()` returns while the handshake is still in flight, and opening then throws `std::runtime_error` from the backend.
- **A mutator called from inside a handler does not deliver its events before that handler returns.** The event drain refuses to re-enter and re-runs afterwards. Sends and other mutators drain packets synchronously; credit-only calls share the final drain after the current batch of handlers unwinds.
- **There is no `co_await` anywhere in the QUIC surface.** If you want coroutine ergonomics, park on your own `async_awaiter<T>` completed by a `dispatch(...)` handler — after copying the payload. See [what has no coroutine form](./gaps.md#quic-has-no-coroutine-surface-at-all).
- **Do not move a stream across threads.** Keep the `io_handler` on the core that owns the endpoint and delegate work through `qb` events that carry the connection and stream ids.
  <!-- src: qb/src/qb/io/async/quic/io_handler.h:138-154 -->
- **HTTP/3 semantics are not here.** Server push, request/response framing, and QPACK belong to `qbm/http`. The `qb-io` layer carries opaque stream bytes under the `h3` ALPN.

## V1 limits

The native QUIC layer is intentionally transport-only:

- no HTTP, QPACK, request, or response concepts live in `qb-io`;
- no QUIC stream extraction across listeners;
- no migration of a connection *across cores/threads* — QUIC path migration (NAT rebind and connection-id rotation) is supported, but always within the one core that owns the endpoint (see [Connection migration](#connection-migration));
- HTTP/3 server push and HTTP semantics belong to `qbm/http`.

`SO_REUSEPORT`, a central connection-id dispatcher, and moving a live connection between cores can be layered on top later, but the model remains one endpoint owner per UDP socket.

## See also

- [qb-io module overview](./README.md)
- [Transports](./transports.md) — TCP, UDP, and the transport abstraction QUIC sits beside
- [SSL/TLS transport](./ssl_transport.md) — the OpenSSL dependency QUIC shares
- [Protocols](./protocols.md) — declaring a `Protocol` for stream sessions
- [Async system](./async_system.md) — the listener, watchers, and event loop the endpoint binds to
