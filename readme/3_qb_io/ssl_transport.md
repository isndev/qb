# Secure TCP with SSL/TLS

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported) — 90fa721f

`qb-io` layers OpenSSL-backed SSL/TLS over its TCP stack, with secure-by-default client verification, a context-holding listener, and a stream transport that drains OpenSSL's internal buffers.

**Prerequisites:** [Transports](./transports.md) · [The async runtime](./async_system.md) — **See also:** [Native QUIC transport](./quic_transport.md) · [qb-io utilities](./utilities.md)

## Summary

Secure TCP in `qb-io` is the plain TCP stack with an OpenSSL encryption layer spliced
underneath the same stream and async interfaces. The pieces are:

- `qb::io::ssl::Context` — **the preferred way to configure TLS.** A value-semantic,
  reference-counted, secure-by-default handle over an `SSL_CTX`: copyable (copies share one
  context, freed exactly once — no user `SSL_CTX_free`), fluent (`Context::client()` /
  `Context::server(cert, key).alpn({"h2"})`), fail-closed (a bad cert yields a falsy Context
  whose `error()` explains why). Hand it to a socket or listener; there is no raw context
  lifetime to manage. See [The `ssl::Context` type](#the-sslcontext-type).
- `qb::io::tcp::ssl::socket` — a `tcp::socket` that owns an OpenSSL `SSL*` and runs the
  handshake plus transparent `SSL_read`/`SSL_write`. Build it from a `Context`
  (`ssl::socket{ssl::Context::client()}`) or let `connect()` auto-create a secure client one.
- `qb::io::tcp::ssl::listener` — a `tcp::listener` that holds a `Context` and mints a
  configured `ssl::socket` per accepted connection.
- `qb::io::transport::stcp` — the `stream<ssl::socket>` specialization that backs every
  asynchronous secure session.
- Free functions in `qb::io::ssl` for building and configuring raw `SSL_CTX` objects — the
  advanced/escape-hatch layer, kept permanently but superseded by `ssl::Context` for most uses.

The whole slice compiles only when the build was configured with OpenSSL available; see
[Build gating](#build-gating). Throughout, the socket and listener follow `qb-io`'s
ownership conventions: they are move-only, and the listener holds a **refcounted**
`ssl::Context` rather than owning the raw `SSL_CTX` outright — `~listener()` frees nothing,
and the `SSL_CTX` dies when the last `Context` copy *and* the last `SSL` minted from it are
gone (`src/qb/io/tcp/ssl/listener.cpp:31`; `src/qb/io/tcp/ssl/context.cpp:255`).

```mermaid
flowchart TB
    STCP["transport::stcp<br/>stream&lt;ssl::socket&gt; — is_secure() == true"]
    STCP --> SS["tcp::ssl::socket<br/>owns SSL* — SSL_read / SSL_write, runs the handshake"]
    SS --> TS["tcp::socket<br/>native handle (base)"]
    L["tcp::ssl::listener<br/>holds a refcounted ssl::Context"] -- "mints a configured ssl::socket per accept" --> SS
```

> **Linking the SSL slice changes one process-wide setting.** `qb/io/tcp/ssl/init.cpp` runs a
> static initializer that calls `SSL_library_init()`, `SSL_load_error_strings()`,
> `OpenSSL_add_all_algorithms()` **and `signal(SIGPIPE, SIG_IGN)`**
> (`src/qb/io/tcp/ssl/init.cpp:62-71`). Ignoring `SIGPIPE` is what stops a write to a
> half-closed socket from killing the process, and it is almost always what you want — but it
> is an observable side effect of linking, not of calling anything, so a program that relied on
> the default disposition needs to reinstate it after startup.

## Build gating

The SSL transport is an optional feature. The CMake option `QB_WITH_SSL` defaults to `ON`,
but OpenSSL is found by `find_package(OpenSSL QUIET)` and is **never** fetched. If OpenSSL
is not present, `QB_WITH_SSL` is forced `OFF`, the resolved capability `QB_HAS_SSL` becomes
false, and the entire SSL/TLS slice is absent.

<!-- src: qb/cmake/qbConfig.cmake:160, qb/cmake/qbDependencies.cmake:130-161 -->

An OpenSSL whose headers, `libssl` and `libcrypto` are not one major stops the configure instead, QUIC or not, on
Linux and macOS: FindOpenSSL caches the three apart, and a cache cleared in part -- one entry removed while
`OPENSSL_ROOT_DIR` moved to another OpenSSL -- built a TLS that crashed (Huly QB-1190). The message names the three
entries and their majors; remove all three from the cache, or configure with `--fresh`. qb needs OpenSSL 3.0 or later
(`crypto.h` uses its `EVP_MAC` API), and an older one stops the configure on every platform, by the version
FindOpenSSL reports or by the one its header says -- LibreSSL, by its marker, too: the message names the version, the
paths and the remedy, another OpenSSL through `OPENSSL_ROOT_DIR` with the three entries removed (on Windows, `-U
"LIB_EAY*" -U "SSL_EAY*"` for the two libraries: FindOpenSSL caches them there under those names), or
`-DQB_WITH_SSL=OFF` (Huly QB-1213); before, one whose majors agreed configured and failed at its compile. Headers that
old whose majors disagree are refused for being too old, not as a cache cleared in part: a release that old may number
its libraries apart from itself, as RHEL 7 names 1.0.2k's `libssl.so.10`. One whose `opensslv.h` carries no version --
none of `OPENSSL_VERSION_NUMBER`, `OPENSSL_VERSION_STR` and `OPENSSL_VERSION_MAJOR` there or in what it includes with
a relative quoted `#include`, two levels deep, comments removed, FindOpenSSL reporting none either -- stops it the
same way, with the same remedy, naming the angle includes it did not follow: BoringSSL's, which keeps its version in
`base.h` and has no `EVP_MAC_fetch()` (Huly QB-1262). A version found in an included file is held to 3.0 too, and
BoringSSL's or AWS-LC's marker in a file read refuses whatever version it says. A file of that chain that cannot be
read decides nothing, and a warning names it.

<!-- src: qb/cmake/qbOpenSSL.cmake:226-382, :763-905 (_qb_openssl_carries_version, _qb_openssl_read_version) -->

| Symbol | Meaning |
| --- | --- |
| `QB_WITH_SSL` | User-facing request (CMake option, default `ON`). Forced `OFF` if OpenSSL is missing. |
| `QB_HAS_SSL` | Resolved capability after dependency probing. Gates the compile definition and the headers below. |

All SSL headers — `qb/io/tcp/ssl/socket.h`, `qb/io/tcp/ssl/context.h`,
`qb/io/tcp/ssl/listener.h`, `qb/io/transport/stcp.h` and `qb/io/transport/saccept.h` — require
an OpenSSL-enabled build. They are still installed; without `QB_HAS_SSL` they stop at an `#error` that says so,
through `qb/io/tcp/ssl/openssl_required.h`, the one place they reach `<openssl/ssl.h>` (since 3.3, Huly QB-1015 —
they used to include it regardless: "file not found" on a host without the OpenSSL headers, a silent compile against
code qb never built on a host with them).
The `use<>::tcp::ssl` async aliases in `qb/io/async.h` are themselves guarded by
`#ifdef QB_HAS_SSL`, so code that references them must also be compiled under that definition.

<!-- src: qb/src/qb/io/async.h:113-127 -->

> The crypto and JWT toolbox shares this OpenSSL dependency, but does not fail the same way.
> `qb/io/crypto_jwt.h` `#error`s at compile time unless `QB_HAS_SSL` is defined;
> `qb/io/crypto.h` compiles either way, because its gate is per **member** — the class keeps
> everything that needs no OpenSSL (the hex codec a cleartext qbm-pgsql build depends on) and
> drops the rest, so a no-SSL build fails at the call site (`no member named 'md5' in
> 'qb::crypto'`). A non-SSL build has neither secure transport nor the OpenSSL-backed crypto.
> <!-- src: qb/src/qb/io/crypto.h:33-44, qb/src/qb/io/crypto_jwt.h:36-38 -->

## Core components

### The `ssl::Context` type

Declared in `qb/io/tcp/ssl/context.h`. A `Context` is a value: copy it and both copies share the
same reference-counted `SSL_CTX`, destroyed exactly once when the last copy — and the last `SSL`
minted from it — is gone. There is no user-visible `SSL_CTX_free`, so the double-free / leak
footguns of hand-rolled OpenSSL ownership are structurally impossible.

<!-- src: qb/src/qb/io/tcp/ssl/context.h:157 -->

It is **secure by default** and **fails closed**: `Context::client()` pins TLS 1.2+, loads the
system trust store ([on Windows, the authorities Windows trusts](#the-systems-authorities-and-windows)), and
verifies the peer; a construction or configuration error (a missing cert, a
bad cipher list) yields a falsy Context whose `error()` explains why — it never silently degrades to
an insecure context.

```cpp
// Server: one shared, fluently-configured context.
auto ctx = qb::io::ssl::Context::server("cert.pem", "key.pem").alpn({"h2", "http/1.1"});
qb::io::tcp::ssl::listener listener{ctx};              // shared by ref-count across every accept

// Client: secure by default; per-connection SNI on top.
qb::io::tcp::ssl::socket client{qb::io::ssl::Context::client().alpn({"h2"})};
client.sni("example.com").connect(ep);
```

The factories are `Context::client()`, `Context::server(cert, key)`, and two escape hatches for
wrapping a raw `SSL_CTX*`: `Context::adopt` (transfer the caller's reference) and `Context::share`
(take a new reference; the caller keeps theirs).

<!-- src: qb/src/qb/io/tcp/ssl/context.h:173-202 -->

**A certificate file is a chain.** `Context::server(cert, key)` and `identity(cert, key)` load every
certificate the PEM file holds -- the leaf first, then the intermediates a peer needs to reach the anchor
it trusts -- and so do the raw `create_server_context` and `configure_client_certificate`. Until 3.3 all
three read the leaf only, so a certificate an intermediate issued failed every verifying peer that did
not already hold that intermediate (Huly QB-611); a file that holds only the leaf is served as before,
and the verification itself is unchanged.

<!-- src: qb/src/qb/io/tcp/ssl/context.cpp:498-499 (identity loads the chain), qb/src/qb/io/tcp/ssl/socket.cpp:218 (create_server_context), :315 (configure_client_certificate) -->

Configuration is a fluent chain (`min_version`/`max_version`, `verify`, `trust`/`trust_system`,
`identity`, `alpn`, `ciphers`/`ciphersuites`/`curves`, `dh_params`, `session_cache`/
`session_timeout`); each call is a no-op once the Context has errored, so a single `ok()` check at
the end suffices. The verification, key-log and SNI hooks are **typed** callbacks (`on_verify` /
`on_keylog` / `on_sni` take `std::function`s, not raw C pointers): the closures live on the
context's `SSL_CTX` ex-data, so they are reachable from every minted `SSL` and are destroyed with
the context. `VerifyMode` is `none` / `peer` / `peer_require` (the last adds fail-if-no-cert, i.e.
mutual TLS); `TlsVersion` is `v1_2` / `v1_3`. Since 3.3 OCSP has its pair of typed callbacks too,
`on_ocsp_staple` and `on_ocsp_response` ([below](#ocsp-stapling)), and every typed callback that
throws fails closed instead of carrying the exception through OpenSSL's C frames, which terminated
the process.

<!-- src: qb/src/qb/io/tcp/ssl/context.h:63 (TlsVersion), :73 (VerifyMode), :250-254 (typed on_keylog/on_verify/on_sni) -->

The raw `qb::io::ssl::` free functions and `socket::init(SSL*)` / `listener::init(SSL_CTX*)` remain
available as an advanced escape hatch for fully hand-built configurations.

**Where a refusal's reason is.** A call that answers only a `bool` or a null pointer — these free
functions, the settings of a listener or of a socket — leaves OpenSSL's entry in the thread's error
queue when OpenSSL refuses it: read it with `ERR_get_error()`, as after OpenSSL's own call. A call
that tells its reason leaves none: a `Context` in `error()`, a connect whose TLS set-up is refused in
`tls_failure()` (3.4, Huly QB-1395; `get_last_ssl_error_string()` names it too), an accept in the
log. What your program had left in the queue changes neither the reason nor the entries it finds
afterwards. A handshake step, a read and a write differ: each empties the queue before its call, as
OpenSSL asks, and one that fails leaves what OpenSSL queued.

#### OCSP stapling

A server staples the OCSP response for its certificate to the handshake, so its clients learn the
certificate is not revoked without asking the CA themselves. Both ends are typed on the `Context`
(3.3, Huly QB-83):

```cpp
// src: derived from qb/src/qb/io/tcp/ssl/context.h:255-266 (on_ocsp_staple, on_ocsp_response), :109-135 (OcspContext)
// Server: hand OpenSSL the DER response your refresher fetched from the CA (empty: staple nothing).
auto server_ctx = qb::io::ssl::Context::server("cert.pem", "key.pem")
                      .on_ocsp_staple([&cache](std::string_view /*servername*/) { return cache.current(); });

// Client: ask every server for its staple and judge it -- false fails the handshake.
auto client_ctx = qb::io::ssl::Context::client().on_ocsp_response([](qb::io::ssl::OcspContext &ocsp) {
    if (ocsp.response().empty())
        return false;   // must-staple: no response, no connection
    return my_ocsp_check(ocsp.response(), ocsp.native());   // d2i_OCSP_RESPONSE, OCSP_basic_verify, OCSP_resp_find_status
});
```

- **The client check asks for the staple itself.** Setting `on_ocsp_response` makes every connection
  of the context request one; it is then called once the server's certificate has arrived, with an
  empty response when none was stapled -- a must-staple client rejects that, a tolerant one accepts.
  Returning `false` fails the handshake.
- **What the server staples must be real.** OpenSSL 3.6 parses the response on both ends: the server
  staples it only when it parses and names the certificate being served (serial and issuer), never
  for a self-signed certificate, and a client fails a staple that does not parse before any check
  runs. Earlier versions pass the bytes through as given.
- **One slot per role pair.** OpenSSL keeps ONE status callback per `SSL_CTX` for both roles, and
  each typed callback shares its slot with the raw setter of the same job
  (`set_ocsp_stapling_client_callback`, `set_ocsp_stapling_responder_server`,
  `listener::set_ocsp_stapling_responder_callback`; likewise `on_verify`, `on_sni`, `on_keylog`): on
  one context, whichever was set last is the one OpenSSL calls.
- **A callback that throws fails closed.** It is caught where OpenSSL calls it: a verify or an OCSP
  check rejects the handshake, an SNI router aborts it, a stapler staples nothing, a keylog line is
  lost. Before 3.3 the exception crossed OpenSSL's C frames and the process terminated.
<!-- src: qb/src/qb/io/tcp/ssl/context.cpp:186-219 (one status trampoline, by role; the staple handed to OpenSSL; the check's verdict), :681-697 (on_ocsp_response asks for the staple); qb/src/qb/io/tcp/ssl/context.h:238-246 (the shared slots, failing closed) -->

### `qb::io::tcp::ssl::socket`

Declared in `qb/io/tcp/ssl/socket.h`. Inherits `qb::io::tcp::socket` and owns the OpenSSL
`SSL*` through a `std::unique_ptr<SSL, …>`, plus an optional `ssl::Context` it was built from.
It is move-only (the copy constructor is deleted; move assignment releases the existing `SSL`
before taking over the source, and move construction is that assignment into an empty socket; the
`SSL`'s reference to its reference-counted `SSL_CTX` is dropped by `SSL_free`, never by a direct
`SSL_CTX_free`), so ownership of the native handle, the `SSL`, the context and the recorded
failure (`tls_failure()`) transfers on move: the moved-from socket answers none (3.4).
A socket that connects again keeps its `SSL` and what the program set on it. After a connection that
left a renegotiation unfinished, which OpenSSL refuses another handshake, the connect takes a copy of
it: ask `ssl_handle()` again after a connect (3.4, Huly QB-1270). OpenSSL cannot read back everything a
program sets on an `SSL` itself, and the copy lacks that: its groups, an ALPN list (the one of
`set_alpn_protocols()` is kept), a maximum fragment length, the callbacks of a pre-shared key. Set them
on the `ssl::Context`, whose every `SSL` has them. Certificate Transparency asked for on the `SSL` alone
is never dropped: OpenSSL copies it from 4.1 on, and with an older one that connect is refused.

```cpp
class QB_API socket : public tcp::socket {
    // ...
public:
    constexpr static bool is_secure() noexcept { return true; }

    void init(SSL *handle = nullptr) noexcept;

    int connect(endpoint const &ep, std::string const &hostname = "") noexcept;
    int connect(std::vector<qb::io::endpoint> const &endpoints, std::string const &hostname) noexcept; // 3.3
    int connect(uri const &u) noexcept;
    int connect_v4(std::string const &host, uint16_t port) noexcept;
    int connect_v6(std::string const &host, uint16_t port) noexcept;

    int n_connect(qb::io::endpoint const &ep, std::string const &hostname = "") noexcept;
    int connected() noexcept;          // drives SSL_connect/SSL_accept after non-blocking connect

    int handshake_status() noexcept;   // 1 done, 0 needs I/O, -1 fatal
    [[nodiscard]] bool handshake_wants_write() const noexcept;   // 3.3: which I/O a pending one waits on
    [[nodiscard]] bool handshake_complete() const noexcept;

    int read(void *data, std::size_t size) noexcept;        // SSL_read
    int write(const void *data, std::size_t size) noexcept; // SSL_write
    int disconnect() noexcept;                              // close_notify, then the TCP shutdown — see below
    void close(int shut_how = QB_SD_BOTH) noexcept;         // 3.4: the session off the descriptor, then its close
    bool close_notify() noexcept;                           // 3.4: this side's TLS end of stream, once, never awaited
    void quiet_shutdown() noexcept;                         // 3.4: end the TLS session without it
    void mark_cut() noexcept;                               // 3.4: the stream goes on, its end says nothing

    void set_insecure() noexcept;                           // opt out of peer verification
    [[nodiscard]] bool verify_peer() const noexcept;

    [[nodiscard]] SSL *ssl_handle() const noexcept;
};
```
<!-- src: qb/src/qb/io/tcp/ssl/socket.h:396-1375 -->

Key behaviors verified in the header:

- **Initialization.** A default-constructed `ssl::socket` is uninitialized. `init(SSL*)`
  takes ownership of an `SSL` handle (created with `SSL_new` from an `SSL_CTX`). The
  blocking `connect*` family builds an `SSL_CTX` and handle for you when none is supplied,
  which is why those calls work directly on a default-constructed socket.
- **Async connector with a Context.** For full control the async connectors take a caller-built
  `ssl::Context` socket — a private CA (`trust`), a client certificate (`identity`, mutual TLS), or a
  custom verify mode: `connect(ssl::socket{Context::client()…}, uri, cb)`, and the STARTTLS sibling
  for PostgreSQL `SSLRequest` / SMTP·IMAP `STARTTLS`. The negotiator policy is **not deducible**, so
  that one must be spelled with explicit template arguments —
  `starttls_connect<Socket, Negotiator>(socket, uri, cb)`. A negotiator that throws fails the connect
  as one that answers `fail` does: the exception is logged, and the callback told once (3.4, Huly
  QB-1353). Both async connect overloads also take a
  trailing `bool verify_peer = true`, applied as `set_insecure()` before `n_connect` — the
  asynchronous equivalent of calling `set_insecure()` yourself. The `qbm`
  PostgreSQL (`ssl_root_cert`/`ssl_cert`/`ssl_key`) and Redis (`set_ssl_root_cert` /
  `set_ssl_client_certificate`) clients drive exactly this path.
  <!-- src: qb/src/qb/io/async/tcp/connector.h:1203-1208 (starttls_connect, Negotiator_ not deducible), :1108 (connect verify_peer), :1132 (connect with existing socket), :800-802 (verify_peer applies set_insecure) -->
- **Return convention.** `connect*` and `n_connect*` return `int`: `0` on success — the
  value of `qb::io::SocketStatus::Done` — and non-zero on failure, generically
  `SocketStatus::Error` (`-1`). `n_connect*` returns the underlying non-blocking TCP
  result, so a connect still in progress is not an error.
  A **failed peer verification is not a distinct return value.** It fails the TLS
  handshake in `handCheck()`, which disconnects and returns `-1`, so `connect()` reports
  `-1` exactly as any other handshake error does. The enum's third enumerator,
  `SocketStatus::CertificateError` (`1`), is part of the public surface but is returned by
  nothing in qb; to tell a verification failure apart, read `SSL_get_verify_result()` or
  the OpenSSL error queue.
  <!-- src: qb/src/qb/io/system/sys__socket.h:1808-1812 (SocketStatus enumerators) -->
  <!-- src: qb/src/qb/io/tcp/ssl/socket.cpp:1074-1097 (connect return gate), :1278-1298 (n_connect), :941-994 (handCheck) -->
- **Handshake progress.** `handshake_status()` returns `1` when the TLS handshake is
  complete, `0` when OpenSSL needs more socket readiness (`WANT_READ`/`WANT_WRITE`, or since
  3.4 a socket error it keeps the handshake after, as `ENOBUFS`), and `-1` on a fatal error.
  `handshake_complete()` reports whether it finished successfully. `do_handshake()` is an
  inline alias for the internal handshake check.
- **Which readiness, since 3.3.** After a `0`, `handshake_wants_write()` says which one:
  `true` when OpenSSL's output did not fit the socket (or met such an error), `false` when
  it waits for the peer's bytes (OpenSSL's own `SSL_want_write`; no I/O). Watch that one
  direction, never both: a
  connected socket is always writable, so a write watch on a handshake that waits to read
  wakes a level-triggered loop on every pass until the peer answers. The async connectors
  do exactly that on all three paths (a direct connect, the turn that completes an
  in-progress one, a STARTTLS upgrade); until 3.3 they watched both, and every client
  handshake spun the loop for a round trip (Huly QB-301).
  <!-- src: qb/src/qb/io/tcp/ssl/socket.cpp:1322-1326 (handshake_wants_write); qb/src/qb/io/async/tcp/connector.h:535-542 (pending_handshake_events), :655, :874, :1061 (the three paths) -->
- **`read()`'s return convention is not the plain socket's.** It returns the number of
  decrypted bytes on success; **`-1` on an orderly peer shutdown** (OpenSSL's
  `SSL_ERROR_ZERO_RETURN` — the peer sent `close_notify`), so the framework's error path
  disposes the session; **`0` when OpenSSL needs more bytes from the peer** (`WANT_READ`) or a
  handshake step in progress waits for the peer; and, since 3.4, **`-1` with a would-block** when
  the read must WRITE first and the socket cannot take that write — `read_wants_write()` is then
  true: read again when the socket can take a write (next bullet). That is the inverse of
  `tcp::socket::read`, which also reports peer close as `-1` but leaves the system error at zero — as this one does for the
  peer's `close_notify` since 3.4, whatever an earlier call left there: never a would-block. The header's `@return` block says
  so since 3.4; until then it said `0` for the peer's shutdown and a negative value for `WANT_READ`.
  <!-- src: qb/src/qb/io/tcp/ssl/socket.cpp:1466-1479 (orderly shutdown returns -1), :1481-1482 (WANT_READ returns 0), :1535-1536 (a handshake step that waits for the peer returns 0), :1483-1484, :1538-1545 (a read that must write first: -1, a would-block, read_wants_write()) -->
- **A TLS failure is told, never a clean end (3.4).** A `read()`, a `write()` or a handshake step
  that fails on TLS's account records what failed it — `tls_failure()`, and its reason in
  `tls_failure_message()`, built when asked — and leaves the system error at
  `qb::io::ssl::failure_marker` (`std::errc::protocol_error`), never 0 nor a would-block; a
  socket error is told as itself. Every end is told the error of the call that failed, never a
  teardown call's: a handshake that failed (a certificate refused, an alert) and a TLS error after
  it, OpenSSL's first queued error, the cause, in `qb::io::ssl::openssl_category()` ("qb.ssl"). In
  "qb.ssl.stream", the scoped enumeration `qb::io::ssl::error`: a stream that ended without the
  peer's `close_notify`, `stream_truncated` (OpenSSL 3's "unexpected eof while reading"); an
  `SSL_ERROR_SYSCALL` with no system error set, or an `SSL_ERROR_SSL`, with nothing queued, `unspecified_system_error`;
  an answer of `SSL_get_error()` qb does not handle — a call OpenSSL suspended for a callback qb
  never resumes, in the handshake, a read or a write —, `unexpected_result`; and a handshake the
  peer ended properly before it completed — its `close_notify`, or its FIN where the application
  set `SSL_OP_IGNORE_UNEXPECTED_EOF` —, `handshake_not_completed`, never a clean end; and a TLS
  setup refused before any handshake — the socket's `ssl::Context` not usable, or OpenSSL refusing
  the session object or a setting with no reason queued (a reason it queued is the record, in
  "qb.ssl") —, `setup_failed`, its message naming the context's own `error()`. A reset is
  ECONNRESET, inside the handshake too. The names are Boost.Asio's (`boost::asio::ssl::error`),
  `handshake_not_completed` qb's own; compare `event.error_code` with them, never an `int`. An io
  object tells the failure in `event::disconnected` — `error_code`, and the reason in `message` —
  where it tells a call's own error, never for a lingering close or an end a reason made; a plain
  transport records nothing. A transport of one's own that holds the TLS socket as a member says
  that it forwards the record, or its failures are told `std::errc::protocol_error` in
  `std::generic_category()`: see
  [A transport of one's own over the TLS socket](#a-transport-of-ones-own-over-the-tls-socket).
  A connect that fails under the async
  connector hands its callback a socket that is never open and carries the record, the thread's
  error the connect's own; a `co_await tcp::connect()` resumes empty, its awaiter's `error()` and
  `message()` saying why. 3.3 told each as the peer's clean end — reason 0, no error — or with the
  error of the teardown's `shutdown()`. **A server sees it first**: plain HTTP sent to its TLS port
  is told "qb.ssl" "http request"; a connect and a FIN with no octet — a health check — and a client
  that leaves without `close_notify`, `stream_truncated`; a client that resets, ECONNRESET. A
  server has nothing to recover from a truncation: its peer left. An alert's text differs by
  OpenSSL version ("tls alert", "ssl/tls alert", "sslv3 alert"): compare the code. Unchanged: the
  peer's `close_notify` is the one clean end of an established stream, and a write refused after
  this side's `close_notify` tells EPIPE (WSAESHUTDOWN on Windows). qb sets no
  `SSL_OP_IGNORE_UNEXPECTED_EOF` (curl and nginx set it, and tolerate the truncation): qb-io tells,
  the protocol decides — RFC 9112 section 9.8 makes a close-delimited HTTP response complete only
  after a closure alert. An application that sets it on its context gets the clean end it asked
  for once the handshake has completed.
  <!-- src: qb/src/qb/io/tcp/ssl/socket.cpp:1895-1962 (record_failure_), :1965-1982 (handshake_failed_: the error read before the close, set after), :989 (a handshake that did not complete), :1511-1533 (a TLS error of a read; the read's last arm), :1588-1617 (a write's TLS error, the peer's end, the write's last arm), :1985 (tls_failure), :2036 (tls_failure_message, built when asked); qb/src/qb/io/tcp/ssl/error.h:51-70 (error), :77 (failure_marker), :80 (stream_category), :87 (openssl_category); qb/src/qb/io/async/teardown.h:541-554 (failure_told), :571-576 (disconnected_of); qb/src/qb/io/tcp/ssl/socket.h:1183 (tls_failure); qb/src/qb/io/async/tcp/connector.h:423 (deliver_failed), :1270 (connect_failure), :1441 (error) -->
- **Read drains less than requested.** Because OpenSSL can hold already-decrypted
  application data internally, generic streaming code should use `transport::stcp`, which
  counts it for the async bases to read (see [The stcp transport](#the-stcp-transport)).
- **A read that must write first, a write that waits for the peer (3.4, Huly QB-1270).** A
  handshake can start in the middle of a connection, and the direction a call then waits for is
  not its own. `SSL_read()` writes when a handshake message answers what it read — a TLS 1.2
  client's ClientHello answering its server's HelloRequest; a server's answer to a renegotiation
  its context allows the client (`SSL_OP_ALLOW_CLIENT_RENEGOTIATION`: OpenSSL 3 refuses one by
  default); a TLS 1.3 client's Certificate and Finished answering a CertificateRequest sent after
  the handshake (`SSL_set_post_handshake_auth()`); a server's own handshake flight, which its
  first reads drive. And `SSL_write()` takes nothing while such a handshake waits for the peer's
  next message. When the socket cannot take that read's write now, `read()` answers `-1` with a
  would-block and `read_wants_write()` is true — a socket error the write met that OpenSSL lets
  the session go on after (`ENOBUFS`) included; when a write takes nothing because OpenSSL waits
  for the peer, `write()` answers `0` and `write_wants_read()` is true. A handshake step that
  meets such an error — a server's flight, a client's ClientHello — is kept the same way:
  `handshake_status()` answers `0` and `handshake_wants_write()` `true`, where it ended the
  connection; a blocking `connect()`, which has no later pass to make the step again, fails on it,
  as before. The io objects — `io<>`, `input<>`, `output<>`, the server sessions — wait for what
  OpenSSL waits for: writability alone for that read (OpenSSL reads nothing before that write
  leaves, and readability watched beside it — input queued behind the peer's handshake message —
  would wake the loop on every pass), and the read made again when it comes; readability for that
  write, and the write made again by the read that takes the peer's message. A handshake under way
  after the first — `rehandshaking()`, OpenSSL's `SSL_in_init()` on a connected socket — is driven
  by the read, and what `io<>` or a session has queued is written once it completes: OpenSSL takes
  the peer's application data during such a handshake from `SSL_read()` alone (a TLS 1.2 server
  may send it behind its HelloRequest), and an `SSL_write()` made then drives the handshake too.
  Not during a `close_after_deliver()` drain, whose read pass is off, nor for `output<>`, which
  never reads: their write still drives it, as before. A renegotiation OpenSSL defers behind a
  record it holds unwritten — a HelloRequest read while the socket could not take this side's last
  record — starts at its next read or write with nothing left to write: once that record has left,
  `io<>` makes the read. An empty write arm made before or during the wait (`ready_to_write()`, `publish()` with
  no operand) still earns its `eos`, and the read's writability earns none. Until 3.4 a read that
  had to write first waited for readability: the peer, waiting for that message, sent nothing
  more, and the connection stalled until a timeout — measured, with the write refused once or with
  a really full socket: a renegotiation, a client certificate asked for after the handshake, a
  server's handshake flight —; with input queued behind the peer's message the loop dispatched
  that read on every pass; an `ENOBUFS` it met ended a connection OpenSSL lets go on. A write that
  waited for the peer kept writability watched on a socket that stays writable: the loop
  dispatched it on every pass until the peer answered — a renegotiation with output queued, a
  greeting queued before the handshake completed. A HelloRequest read while a record waited for
  room, or after a socket error the write was made again after, was never answered once the socket
  drained: the last write sent the record, and the loop waited for readability. And a client that
  answered application data its server sent behind a HelloRequest wrote during the renegotiation,
  and the connection ended when the server's next record was application data too (measured with
  OpenSSL 3.5, 3.6 and 4.1: two records behind the HelloRequest; the client disconnected with no
  error reported). Not a read's write: a TLS 1.3 KeyUpdate the peer requests is answered by this
  side's next write, never by its read (OpenSSL's choice, measured with OpenSSL 3.5, 3.6 and 4.1),
  and nothing waits for it.
  <!-- src: qb/src/qb/io/tcp/ssl/socket.cpp:1483-1484 (WANT_WRITE: the read must write first), :1485-1510 (a socket error OpenSSL lets the session go on after, kept), :1535-1546 (-1, a would-block, read_wants_write()), :1570-1574 (WANT_READ: write() 0, write_wants_read()), :957-971 (a handshake step's error kept), :1076-1083 (a blocking connect fails on it); qb/src/qb/io/tcp/ssl/socket.h:864-866 (read_wants_write), :878-880 (write_wants_read), :894-896 (rehandshaking); qb/src/qb/io/async/io.h:6943-6944 (io<>: the read that waits to write), :5064-5072 (writability alone), :5339-5364 (the read made again, the empty arm's eos, readability for a write that waits for the peer), :6767 (the write pass), :5775-5776 (an empty arm while the read waits), :7055-7066, :5111-5122 (a handshake after the first: the read drives it), :6760-6761, :5137-5151 (a record OpenSSL held has left: a read follows), :3400-3401, :3534-3537 (input<>), :4398-4402, :4553-4555 (output<>) -->
- **`disconnect()` ends the TLS stream before it closes the socket (3.4, Huly QB-1270).** TLS has
  its own end of stream, the `close_notify` alert: a peer that reads the TCP FIN without it cannot
  tell a stream its sender ended from one something cut, and OpenSSL 3 reports it as an error
  (`SSL_R_UNEXPECTED_EOF_WHILE_READING`). `disconnect()` writes the alert, then shuts the TCP
  connection down; until 3.4 it sent none, and every connection qb ended read as cut short. It is
  OpenSSL's fast shutdown: `SSL_shutdown()` is called once, the peer's own alert is never waited
  for, and `disconnect()` makes the socket non-blocking for the write and leaves it so — one that cannot
  take the alert now, or that the system keeps blocking, is closed without it. No alert is sent before the
  handshake completed, after a fatal TLS error, after a reset `read()` or `write()` met, while OpenSSL still
  holds a record it could not write whole, on a stream marked cut (`mark_cut()`, below), on an `SSL` handle
  in OpenSSL's own quiet-shutdown mode, or after `quiet_shutdown()`, which ends the session without
  one — for a stream that is cut rather than ended. `close_notify()` sends the alert alone, for a socket you half-close yourself, and leaves
  its blocking mode as it is; after it nothing more can be written: `write()` fails. qb-io knows
  what it has queued, not what you still meant to send: an application that abandons a message
  half-way — a body the end of the connection delimits — calls `transport().quiet_shutdown()`
  before its `disconnect()`.
  <!-- src: qb/src/qb/io/tcp/ssl/socket.cpp:1381-1415 (end_session_), :1418-1422 (disconnect), :1425-1427 (close_notify), :1430-1432 (quiet_shutdown) -->
- **`close()` leaves the session no descriptor (3.4, Huly QB-1424).** The number of a closed descriptor
  is the system's to give again. `close()` takes the `SSL` object off it first: a `read()` or a
  `write()` made afterwards fails with `EBADF` (`WSAENOTSOCK` on Windows), and what the session knows is
  still answered. A BIO you gave the `SSL` object yourself is left as it is unless it speaks through that
  descriptor: over a pair in memory (`BIO_new_bio_pair`) the socket reads and writes whether it holds a
  descriptor or not. `close()` sends no alert: `disconnect()` does. A class of yours derived from the
  socket closes with `tcp::ssl::socket::close()`, not `tcp::socket::close()`.
- **The peer's own `close_notify` is answered (3.4).** Each side sends its alert before it closes
  its sending direction, whoever was first (RFC 8446 6.1): a connection whose peer ended the TLS
  session with its `close_notify` gets this side's own before the close, once, never blocking — a
  peer that makes OpenSSL's two-step shutdown (its alert, then a read for this side's) reads a
  clean end where it read an unexpected EOF until 3.4; one that closed right after its alert has
  left, and the answer is one write nobody reads: no signal, no error reported, the session
  still resumable. OpenSSL's state is the judge of what the peer did: its bare EOF or a fatal
  alert leave no session to end. A reset is a socket error, after which OpenSSL forbids
  `SSL_shutdown()`: `read()` and `write()` record this side's end when they meet one, and
  nothing more is written into that connection — no alert, no SIGPIPE. And the rule above
  holds: output this side still had queued is dropped, so the stream is cut and the answer is
  withheld.
  <!-- src: qb/src/qb/io/tcp/ssl/socket.cpp:1485-1510 (a reset read) -->
- **OpenSSL 4 ends the session on a socket error a receive or an application write meets (3.4).**
  OpenSSL documents `SSL_ERROR_SYSCALL` as fatal in both majors; OpenSSL 4 holds to it: from the
  failing call on, the session is in its error state and every read or write fails at once, with
  no system call and the system error an earlier call left (measured with OpenSSL 4.1.0: a reset,
  a failed receive — in a TLS 1.2 renegotiation too — and a failed write of application data; an
  error met by the write of a handshake message, a KeyUpdate answer or a renegotiation's
  ClientHello, goes on, as every one does with OpenSSL 3). A reset ends the connection as with
  OpenSSL 3, and so does an error qb-io makes a call again after — an `ENOBUFS` on a write, which
  OpenSSL 3 lets qb-io write again: where OpenSSL ended the session (its error state, never
  inferred from its version) `read()` and `write()` report it aborted, `ECONNABORTED`
  (`WSAECONNABORTED` on Windows), an error nobody makes the call again after, so the io object
  ends the connection at once — its peer reads it cut, with no `close_notify`. A session saved
  from a connection a reset ended still resumes (measured).
  <!-- src: qb/src/qb/io/tcp/ssl/socket.cpp:1485-1533 (a read), :1575-1587 (a write), :526-534 (the error) -->
- **A peer can read why this side ended the connection (3.4, Huly QB-1414, QB-1426).** A server that
  refuses a handshake — no client certificate where it requires one, one it does not trust, no
  protocol version in common —, a client that refuses the server's certificate, and either side that
  finds a TLS error after the handshake — a record it cannot decrypt — write the alert that says so.
  The peer may still be sending: over TLS 1.3 a client has finished its handshake, and may have sent
  its first request, before the server judged its certificate. So the side that ends the connection
  shuts its sending side alone and drops what it is sent, where a close would reset the connection
  and could destroy the alert. An io object gives the descriptor to its loop, by the path of
  `disconnect()`: the loop closes it at the peer's EOF, a socket error, `linger()` (2 s by default,
  zero closes at once) or about 16 MiB dropped, and a session is released at once. A connector does the
  same, STARTTLS included, for 2 s at most: its completion runs at once, and a program that blocks in
  `async::run()` until its loop is empty returns when that descriptor is closed. **What it costs:** a
  peer that stays connected holds one descriptor, a watcher and a timer until then. At most 64
  sockets wait so per loop, those of every other close included. One more closes one of them at once:
  the oldest that ended by an alert, whose peer may then lose it, so that a close whose peer waits
  for its last octets is kept; the oldest of all when none ended by an alert. When descriptors run
  out they are all closed. A server that wants none of it sets a `linger()` of zero on its sessions.
  **A socket you drive yourself** — `connected()`, `handshake_status()`, a blocking `connect()` or
  `accept()`, `read()`, `write()` — waits for nothing: what the peer had sent is dropped once, the
  descriptor stays the socket's, and what the peer sends between the error and your `close()` resets
  the connection. Not concerned, and closed at once: a connection whose alert was the peer's, one the
  network or the peer's end cut, and an error found once this side has sent its `close_notify`,
  which no alert follows.
- **`mark_cut()`: a stream that goes on and must not end as whole.** For a socket that leaves its
  owner while output that owner had queued is dropped — `io_handler::extractSession()` calls it:
  the octets are missing from the middle of the stream, so whoever ends it sends no
  `close_notify`. Reads and writes go on; the mark travels with the socket and ends with the
  session.
  <!-- src: qb/src/qb/io/tcp/ssl/socket.cpp:1435-1437 (mark_cut); qb/src/qb/io/async/io_handler.h:244-253 (take_transport_) -->
- **A saved session resumes after its connection was closed (3.4).** Every close tells OpenSSL that
  this side's end of the session is recorded (`SSL_SENT_SHUTDOWN`), with the alert or without it —
  and so does a socket destroyed, assigned or re-`init()`ed while still connected, which writes
  nothing (no alert: nothing said its stream was whole). OpenSSL marks as
  not resumable the session of an `SSL` object freed without that flag, which is what every qb
  close left since the `SSL_shutdown()` call was dropped: a session saved with `get_session()` no
  longer resumed once its connection's socket was destroyed or assigned. A reset is a socket
  error, not a TLS one: the session of a connection its peer reset resumes too. Unchanged, and
  OpenSSL's own rule: a session whose connection ended on a fatal TLS error does not resume — a
  peer's EOF with no `close_notify` is one for OpenSSL 3.
  <!-- src: qb/src/qb/io/tcp/ssl/socket.cpp:1381-1415 (end_session_), :744-762 (release_ssl_) -->
- **A direct `disconnect()` is still a TCP shutdown in both directions.** With input left unread
  that is a reset on Windows, which destroys what the peer has received and not read yet — the
  alert with the rest (a TLS 1.3 server sends its session tickets after the handshake: a client
  driven by hand that never read has them unread). An async object's own close, at its default
  linger, goes through the loop, which reads and drops what the peer still sends before it closes
  (see [TCP and UDP transports](./transports.md)). A close at once does not: a `linger()` of zero,
  a size guard, an object destroyed while still connected close with whatever is unread — and right
  after the handshake a TLS 1.3 client has its server's session tickets unread until a dispatch
  reads them, which may come after the client's first one (on macOS the loopback hands them over
  late). That close resets the peer: on Windows the peer may then lose the client's last bytes and
  its `close_notify`. A client that wants its FIN avoids each: against a `linger()` of zero it keeps
  a non-zero one, or reads once after the handshake — a first message from its server; a size
  guard closes at once whatever the linger (`close_bound()`): after `buffer_overflow`, a write, it
  reads once first, and after `message_too_large` the rest of the oversized message is unread — that
  close resets whatever the client does; and it is not destroyed while connected — it calls
  `disconnect()` and lets the loop run a pass, which hands the descriptor to the loop, before the
  object dies. On macOS
  the FIN leaves after the peer's own too (3.4): XNU refuses a shutdown of both directions once
  its receiving side is shut, and `qb::io::socket::shutdown()` then shuts the sending side alone —
  until 3.4 a socket that answered its peer's `close_notify` sent nothing more until it was closed.
  <!-- src: qb/src/qb/io/system/sys__socket.cpp:1521-1540 (shutdown) -->

#### Secure by default

When `qb-io` builds the client `SSL_CTX` itself — the usual `connect()` / `n_connect()` /
async-connector path — it loads the system trust store, enables `SSL_VERIFY_PEER`, and
verifies the server certificate against the target hostname or IP. A connection to a host
whose certificate does not validate **fails**.

```cpp
// Verifying client (default): rejects a self-signed or untrusted certificate.
qb::io::tcp::ssl::socket c;
int rc = c.connect_v4("example.com", 443);   // 0 only if the chain + hostname verify
```

To opt out — self-signed certificates in tests, pinning handled elsewhere, or a channel
trusted by other means — call `set_insecure()` **before** `connect()` / `n_connect()`.

```cpp
// Opt out of verification for a local self-signed fixture.
qb::io::tcp::ssl::socket c;
c.set_insecure();                            // disables MITM protection — use deliberately
int rc = c.connect_v4("127.0.0.1", 64388);
```
<!-- src: qb/tests/io/system/tls/tls-peer-verification.cpp:242-247 -->

**Supplying your own `SSL` handle through `init(SSL*)` does not opt you out of that policy** — and this is the one place on the page where getting it wrong is a security bug rather than a compile error. `setup_client_ssl()` calls `apply_client_verification_()` unconditionally, and that function branches on whether an `ssl::Context` was supplied, not on whether *you* built the handle. An `init(SSL*)` socket has no `Context`, so it takes the auto-context branch: `SSL_set_verify(ssl, SSL_VERIFY_PEER, nullptr)` plus hostname checking. A `SSL_VERIFY_NONE` mode you set is therefore changed to `SSL_VERIFY_PEER`; OpenSSL keeps an already-installed verification callback when the callback argument is null. `SSL_set_connect_state` is applied to your handle too. Its quiet-shutdown mode is left as you set it: until 3.4 qb turned it on, and a handle in that mode is one whose `disconnect()` sends no `close_notify`.

To keep an `init(SSL*)` handle unverified — the shape every SSL test in the suite uses for a self-signed fixture — call `set_insecure()` before connecting. To keep *your own* verification policy, build a `qb::io::ssl::Context` and pass that instead: the `Context` path is honoured as written.

<!-- src: qb/src/qb/io/tcp/ssl/socket.cpp:1261 (apply_client_verification_ is unconditional), :871-890 (the branch is keyed on _ctx.native() == nullptr), :720-721 (SSL_VERIFY_PEER + hostname on the auto path), :1266 (connect state); qb/src/qb/io/tcp/ssl/socket.h:674-681 (init takes ownership of the SSL) -->

#### The system's authorities, and Windows

The system trust store is what OpenSSL's default locations hold: a file and a directory under its prefix, or the ones
`SSL_CERT_FILE` and `SSL_CERT_DIR` name. On Windows nothing fills them. Until 3.4 a client there refused every public
server with code 20, `unable to get local issuer certificate`, unless the program named a CA file.

Since 3.4 qb also asks Windows, in four places: `Context::client()`, `Context::trust_system()`, a client socket given
no context, and a QUIC client that verifies its server. The rule is one sentence: **qb trusts no authority that Windows
would refuse for that role at that date.** When the peer's chain leads to no authority the context holds, Windows judges
it, for a server or for a client as the connection has it. OpenSSL is then given the root that chain ends at, out of
Windows' store `ROOT`, and verifies as it does everywhere. The limits Windows keeps beside a root -- its uses, the names
it may sign for, the date it stops -- are applied by Windows.

- **Your own authorities answer first.** A chain that leads to one of them is verified as before, and Windows is not
  asked. Where `SSL_CERT_FILE` or `SSL_CERT_DIR` is set, Windows is not asked at all.
- **`trust(file)` adds, on every system.** `Context::client().trust("ca.pem")` trusts that file and the system's
  authorities. Until 3.4 it trusted the file alone on Windows, because OpenSSL's default locations are empty there: **a
  program that names its own authority accepts more servers on Windows than it did**, those Windows trusts, as it always
  has on Linux and macOS. The same goes for an authority given to a `client()` through `native()`, by
  `SSL_CTX_load_verify_locations()`, `X509_STORE_add_cert()` or `load_ca_certificates()`, and for any context that called
  `trust_system()`.
- **To trust your file alone, on every system,** do not start from `client()`:

  ```cpp
  auto tls = Context::adopt(SSL_CTX_new(TLS_client_method())).min_version(TlsVersion::v1_2).trust("ca.pem").verify(VerifyMode::peer);
  ```

  Without its `verify()` such a context verifies nothing. `Context::server(cert, key).trust("clients.pem")` trusts that
  file alone too, and so does a raw `SSL_CTX` given that file and nothing else. A QUIC client names no file of its own:
  `SSL_CERT_FILE` names it, for the whole process, and Windows is then not asked.
- **OpenSSL's own call finds nothing on Windows, as before.** qb adds nothing to a raw `SSL_CTX` that you load with
  `SSL_CTX_set_default_verify_paths()`: `Context::adopt(raw).trust_system()` is the call that also asks Windows.
- **A server that calls `trust_system()` and asks its clients for a certificate** now accepts, on Windows, a client that
  Windows trusts for client authentication. Until 3.4 it accepted none. Name your own authority instead if you mean your
  own clients.
- **Nothing is downloaded, and no revocation is checked.** Windows fetches some authorities only when one of its own
  programs first needs them. A server whose authority is not in `ROOT` yet is refused with code 20: name a CA file for
  it.
- **The errors are OpenSSL's codes.** For a peer that Windows judges:

  | What is wrong | Code |
  | --- | --- |
  | The name is not the server's | 62 |
  | The peer's own certificate has expired, and nothing else is wrong | 10 |
  | The peer's own certificate is not valid yet, and nothing else is wrong | 9 |
  | An issuer or the root is out of date, whatever the peer's own date, and Windows knows no current one | 20 |
  | The peer sends an issuer that is out of date, and Windows holds a current one: Windows accepts the peer, qb does not | 10, or 9 when it is not valid yet |
  | Windows refuses the peer, an issuer or the root for another reason, or nobody trusts the authority | 20 |
  | A call to Windows failed: nothing is added, and the next connection asks again | 20 |

  Where the table says 20, it is 19 when the peer sent its root too. The date is today's, or the one the program set with
  `X509_VERIFY_PARAM_set_time()`. A server that did not renew the intermediate certificate it sends meets the 10 of an
  issuer: OpenSSL answers the same on Linux where the store holds roots alone. A chain that leads to an authority of your
  own keeps the codes it had: 10 for any of its certificates that has expired.
- **`ROOT` is followed.** An authority an administrator adds, removes or limits while the program runs counts for the
  verifications that follow, a moment later: Windows tells the process of the change, in milliseconds as a rule.
- **What Windows disallows is refused, with code 20:** a peer, an issuer or a root in the store `Disallowed`, where the
  user, an administrator or a group policy put it. An expired certificate of the same issuer does not bring it back. A
  current one does: Windows accepts the peer through it, so does qb, and the chain OpenSSL verified can hold the
  disallowed one.

What it costs, as orders of magnitude on one machine: about a millisecond more for a connection that Windows has to
judge, and some tens of milliseconds once, for the first of the process. A session resumed with `resume()` verifies
nothing again, and your own authorities cost what they did.

A hostile peer can make Windows work longer, with a chain of certificates that names one of Windows' authorities. On a
loaded machine it took 0.04 to 0.08 s of the thread for 10 kB of certificates, 0.13 to 0.18 s for 20 kB and 0.25 to
0.29 s for 100 kB, where OpenSSL alone took up to 0.06 s: the time does not follow the size. A client that verifies with
the system's authorities is exposed, and a server only when it called `trust_system()` and asks its clients for a
certificate. The largest chain is what the connection takes, `SSL_get_max_cert_list()`, 100 kB by default:
`SSL_CTX_set_max_cert_list(ctx.native(), n)` lowers it, and an ordinary chain is under 10 kB. A QUIC client has no such
setting: it took 60 kB and refused 70 kB.

<!-- src: qb/src/qb/io/tcp/ssl/windows_trust.cpp -->

#### Pre-handshake configuration

These settings must be applied before the handshake — but only **five of the seven are
cached** on the socket and replayed once the `SSL` handle exists. The other two need a live
handle and are silent no-ops without one, which is the trap on this table:

| Method | Before `connect()`? | Purpose |
| --- | --- | --- |
| `set_sni_hostname(const std::string&)` | cached | Server Name Indication for the next handshake. |
| `set_alpn_protocols(const std::vector<std::string>&)` | cached | Offer ALPN protocols (e.g. `{"h2", "http/1.1"}`). |
| `disable_session_resumption()` | cached | Sets `SSL_OP_NO_TICKET \| SSL_OP_NO_SESSION_RESUMPTION_ON_RENEGOTIATION` and drops any pending session. |
| `request_ocsp_stapling(bool enable = true)` | cached | Request a stapled OCSP response from the server; `false` withdraws this connection's request, never the context's (`on_ocsp_response` keeps asking: a connection that asks for nothing never reaches its verdict). |
| `set_session(qb::io::ssl::Session&)` | cached | Offer a previously cached session for resumption. |
| `set_verify_callback(int(*)(int, X509_STORE_CTX*), int mode)` | **needs a handle** | Per-connection X.509 verification callback. |
| `set_verify_depth(int)` | **needs a handle** | Maximum verification chain depth. |
| `set_insecure()` | any time before the handshake | Disable peer verification on the auto-created context. |

`set_verify_callback` and `set_verify_depth` both open with `if (!_ssl_handle) return false;`. On a default-constructed or `Context`-built socket the `SSL` is minted *inside* `connect()` / `n_connect()`, so calling either beforehand does nothing and returns `false` — a return value it is easy not to check. The windows in which they work are: after `init(SSL*)`, or between `n_connect()` and `connected()`.

`disable_session_resumption()` and `set_session()` are mutually exclusive when deferred; the last call wins.

<!-- src: qb/src/qb/io/tcp/ssl/socket.cpp:1827-1833 (set_verify_callback needs a handle), :1835-1841 (set_verify_depth), :1815 (sni deferred), :1823-1824 (alpn deferred), :1724-1725 (resumption deferred, drops the session), :1743 (ocsp deferred), :1785-1786 (session deferred), :1717 (the two SSL_OP flags); qb/src/qb/io/tcp/ssl/socket.h:1207 (disable_session_resumption), :1221 (request_ocsp_stapling), :1255 (set_session), :1279 (set_sni_hostname), :1292 (set_alpn_protocols), :1302 (set_verify_callback), :1310 (set_verify_depth), :1331 (set_insecure) -->

#### Introspection and sessions

After a successful handshake the socket exposes `get_negotiated_cipher_suite()`,
`get_negotiated_tls_version()`, `get_alpn_selected_protocol()`,
`get_peer_certificate_details()` and `get_peer_certificate_chain()` — all five gate on the
connected flag and return nothing before that. `get_last_ssl_error_string()` does **not**:
it needs only an `SSL` handle, which is what makes it the accessor to reach for after a
*failed* handshake. An answer there is no memory for is thrown, `std::bad_alloc` (since 3.4), never
handed back empty.
<!-- src: qb/src/qb/io/tcp/ssl/socket.cpp:1635 (cipher suite gates on _connected), :1666, :1675, :1684, :1750, :1697-1699 (error string gates only on the handle) -->

`get_session()` returns a `qb::io::ssl::Session` for client-side resumption. The caller
owns it and must release it with `qb::io::ssl::free_session()`. Setting a session does not
guarantee resumption — the server must agree.

<!-- src: qb/src/qb/io/tcp/ssl/socket.h:1132-1158 (introspection), :1230 (peer chain), :1242 (get_session), :359 (free_session) -->

### `qb::io::tcp::ssl::listener`

Declared in `qb/io/tcp/ssl/listener.h`. Inherits `qb::io::tcp::listener` and holds a
value-semantic `qb::io::ssl::Context` — **not** a raw `std::unique_ptr<SSL_CTX, …>`. The context is
shared by reference count with every connection the listener accepts, so there is no `SSL_CTX_free`
bookkeeping and one context can back several listeners. It is move-only (copy construction and copy
assignment are `= delete`).

```cpp
class QB_API listener : public tcp::listener {
    qb::io::ssl::Context _ctx;   // value-semantic, refcount-shared with every accepted connection
    // _alpn_wire: unused since 3.3, kept for the class layout -- the ALPN list
    // set_supported_alpn_protocols() sets lives on the context (Huly QB-308).
    [[maybe_unused]] mutable std::unique_ptr<std::vector<unsigned char>> _alpn_wire;
public:
    constexpr static bool is_secure() noexcept { return true; }

    listener() noexcept;
    explicit listener(qb::io::ssl::Context ctx) noexcept;   // preferred
    listener(listener const &)            = delete;
    listener(listener &&)                 = default;
    listener &operator=(listener &&)      = default;

    void init(qb::io::ssl::Context ctx) noexcept;   // preferred — no raw lifetime to manage
    void init(SSL_CTX *ctx);                        // escape hatch; adopts the caller's ref
    [[nodiscard]] bool reload_context(qb::io::ssl::Context ctx) noexcept;   // 3.3: a renewal, for the next accepts

    ssl::socket accept() const noexcept;
    int         accept(ssl::socket &socket) const noexcept;

    [[nodiscard]] SSL_CTX                     *ssl_handle() const noexcept;
    [[nodiscard]] const qb::io::ssl::Context  &context() const noexcept;   // fail-closed via context().ok()
    // plus context configuration: configure_mtls, set_tls_protocol_versions,
    // set_cipher_list, set_supported_alpn_protocols, enable_session_caching, ...
};
```
<!-- src: qb/src/qb/io/tcp/ssl/listener.h:48 (class listener), :49 (the Context member), :85-96 (move-only), :110 (init), :182 (ssl_handle), :188 (context) -->
<!-- src: qb/src/qb/io/tcp/ssl/listener.h:48-390 (the whole class, `class QB_API listener` to its closing brace) -->

- **Two `init` overloads, and the `Context` one is the one to use.** `init(ssl::Context)`
  takes the value-semantic handle and has no lifetime to manage
  (`src/qb/io/tcp/ssl/listener.h:121`); it is what `async::tcp::acceptor::listen_no_start()`
  calls, and what the TLS round-trip test uses. `init(SSL_CTX*)` is the escape hatch: it
  **adopts** the caller's single reference into the refcounted holder
  (`_ctx = ssl::Context::adopt(ctx)`, `src/qb/io/tcp/ssl/listener.cpp:39-43`). Neither makes
  `~listener()` free anything — its body is empty; the `SSL_CTX` goes when the last `Context`
  copy and the last minted `SSL` are gone. Call either **before** `listen()`; to replace the context
  of a listener that is accepting, `reload_context()` ([below](#renewing-the-certificate-while-serving)).
- **The raw listener does not check its context.** Given one that is not `ok()`, it listens, and every connection
  fails: a context that failed to load still mints a session per connection and its handshake fails; an empty one
  refuses every session, and `accept()` closes the connection and tells ECONNABORTED (`accept(ssock)` returns -1, as
  in 3.3). `context().ok()` is the check to make before `listen()`. The async acceptor makes it: its `listen()` refuses
  a context that is not `ok()`.
  <!-- src: qb/src/qb/io/tcp/ssl/listener.cpp:31 (empty destructor), :39-43 (adopt), :45-48 (init(Context)); qb/src/qb/io/async/tcp/acceptor.h:240 (the acceptor's call) -->
- **`adopt` and `share` mark the context client-role.** A raw `SSL_CTX` brought in that way
  is treated as a client context, so a later `.alpn(...)` on it configures the *client offer*,
  not the server's selection list — a server that adopts a raw context and then calls `.alpn()`
  gets the wrong behaviour with no diagnostic. Build server contexts with
  `ssl::Context::server(cert, key)` instead. (`src/qb/io/tcp/ssl/context.cpp:416`, `:426`.)
- **Accept.** Both `accept()` overloads first perform a plain TCP accept, then create an
  `SSL` object from `_ctx` and associate it with the accepted descriptor. The returned
  (or filled) `ssl::socket` still needs its handshake driven — by `connected()` /
  `do_handshake()` for manual use, or automatically by the async server machinery.
- **Server configuration.** The listener forwards a wide range of context settings,
  including `configure_mtls()` for client-certificate (mTLS) authentication (it requires a certificate
  since 3.4, Huly QB-1384: the handshake of a client that presents none fails, as with
  `VerifyMode::peer_require` on a `Context`; `configure_mtls(ca, SSL_VERIFY_PEER)`, or
  `VerifyMode::peer`, asks for one and serves a client that has none; an `on_verify` hook of the
  context is kept, as by `Context::verify()`, since 3.4, Huly QB-1414, while a raw callback of
  `set_custom_client_verify_callback()` is replaced: set it after),
  `set_tls_protocol_versions()`, `set_cipher_list()` / `set_ciphersuites_tls13()`,
  `set_supported_alpn_protocols()`, `enable_session_caching()`,
  `configure_dh_parameters()`, and `configure_ecdh_curves()`. Each returns `false` if the
  context is not initialized.
- **The ALPN list is the context's.** `set_supported_alpn_protocols()` writes the server's
  accept-list where `Context::alpn()` writes it, on the context
  (`qb::io::ssl::set_alpn_protos_server`, the raw sibling of `set_alpn_protos_client`): every
  listener sharing the context serves it, the context a `reload_context()` leaves keeps it for
  the connections minted from it, and it lives as long as the context. Until 3.3 the listener
  owned the list and registered its address with the context's selection callback, so a context
  that outlived the listener selected from freed memory, and the context a reload left
  negotiated the list set on the next one (Huly QB-308). A context has one selection slot:
  this list, `Context::alpn()`'s and `set_alpn_selection_callback()` replace one another.
  <!-- src: qb/src/qb/io/tcp/ssl/listener.cpp:285-292 (the setter delegates); qb/src/qb/io/tcp/ssl/context.cpp:243-246 (one installer), :705-719 (set_alpn_protos_server) -->

### The stcp transport

`qb::io::transport::stcp` (in `qb/io/transport/stcp.h`) is the
`qb::io::stream<qb::io::tcp::ssl::socket>` specialization that backs every asynchronous
secure session. Its `read()` is one read of the TLS socket, of at most the room left under
the read cap (`max_read_buffer_size()`); it returns `ErrBufferLimitExceeded` only when the
input buffer has no room left before it reads.

A TLS record is decrypted whole, so a read with less room than the record leaves the rest
inside the TLS session: `held_input()` (OpenSSL's `SSL_pending()`) says how many octets. The
socket is empty by then and will raise no readiness event for them. `async::io` and
`async::input` therefore dispatch the component again while its transport holds some, as a
level-triggered loop does for octets still in a socket: once the protocol has consumed, the
read has room and takes them; if it has consumed nothing, the read is refused and the session
ends with `buffer_overflow`, as it would for octets on the wire. Nothing waits inside the
session for the peer's next record.

That dispatch has three bounds. It is for a started component with its protocol in place: one
that calls `stop()` in a handler is left alone, and a read dispatch with no protocol would end
the component. It follows a read that took octets -- a fed event runs in the loop pass that fed
it, so a transport that held input and gave none would never let that pass end. And `start()`
and `ready_to_read()` ask once for what the transport holds, so a component that resumes, or
the new owner of an extracted transport, reads it -- with its protocol in place:
`start(); switch_protocol<P>()` in that order asks while there is no protocol to read with, and
feeds nothing. A component that drives `read()` itself does the same by hand: read again, once
there is room, while `held_input()` is not zero.

A transport of your own that buffers below its descriptor says so with a line,
`static constexpr bool holds_input = true;`, beside a `held_input()` that counts the octets
its next `read()` with room takes. It is then asked itself, one built on `transport::stcp`
too. Without that line its `held_input()` is not called, whatever it returns: a class written
before 3.4 may have one that means something else, and one built on `transport::stcp` is
served by what `stcp` answers. The async base must be able to name the line -- a public
member, or the base a friend as in `async::tcp::client` -- or it is taken for absent, silently.

An ordinary dispatch pays one flag for this. `stcp::read()` records whether it filled the
place it asked for (`last_read_filled()`): only such a read can leave octets of its record
behind, so the bases ask `held_input()` -- a call into OpenSSL -- after such a read alone. A
transport that says `holds_input` may have a `last_read_filled()` for the same purpose; without
one it is asked after every read that took octets. A record carries 16 KiB at most and a read
asks for up to 64 KiB: a read under no pressure from its cap empties its record, and nothing
follows it.

A read that must write first (see « A read that must write first, a write that waits for the
peer » above) takes nothing and returns before the feed: nothing is fed after it. While it
waits, the component watches writability alone, which `start()` and `ready_to_read()` leave as
it is (`async::io`'s `ready_to_read()` while its protocol is in place), and nothing is fed for
what the transport holds: the read made when writability comes takes it. A read reached through
a fed dispatch that meets the peer's handshake message waits for writability as one the socket's
readiness dispatched (3.4, Huly QB-1270).

<!-- src: qb/src/qb/io/async/io.h:6943-6946 (async::io: the read that must write first returns before the feed), :5590-5594 (its start() keeps the wait), :5617-5623 (its ready_to_read() too), :3398-3406 (async::input: the same read), :2673-2676 (its start()), :2692-2699 (its ready_to_read()) -->

A component whose reading is suspended (`pause_reading()`, see
[Protocols](./protocols.md#suspending-and-resuming-the-reading)) is not dispatched for what its
transport holds: `resume_reading()` asks for it, with what the input buffer retained, and the
session's octets are read from the loop after the buffer's. What OpenSSL itself has to read
goes on under a suspension: a handshake under way -- `handshaking()`, `SSL_in_init()` whether
the connection was established before or not, where `rehandshaking()` is a handshake after the
first -- keeps readability watched until it completes, and one that begins under a suspension, with
what the program writes or a step of its own on the session, watches it again. No other read is made:
a renegotiation the peer asks for waits for the resume, and so does the read that follows a record
OpenSSL had held for a full socket. A read that must write first watches writability alone, which is
also what a suspended component watches for an empty write arm: the io layer tells the two apart by
`read_wants_write()`, which since 3.4 is lowered by the next `read()` whatever that read
answers -- a read that brought data used to leave it raised, and it was meaningful right
after a -1 only (3.4, Huly QB-1270) -- and which says, while a handshake is under way,
that its next step is this side's to send: the first message of a connection it opened, or
one the socket refused, to the program's own step on `ssl_handle()` too (3.4, Huly QB-1284).

<!-- src: qb/src/qb/io/async/io.h:7441-7443,7496 (async::io: nothing fed under a suspension), :3317,7465 (async::input), :5210-5227 (the resume asks for what was retained), :5182-5187 (the transport's own reads), :5301-5302 (a handshake a suspended read began), :5345-5346 (a read that waits to write, or a suspended component's empty arm); qb/src/qb/io/tcp/ssl/socket.h:905-907 (handshaking); qb/src/qb/io/tcp/ssl/socket.cpp:1460-1465 (read_wants_write lowered by every read) -->

Until 3.4 a read asked for a whole 64 KiB bucket, larger than any record, or was refused:
nothing could be left behind -- the second read `stcp::read()` then made of `SSL_pending()`
never ran, and is gone -- and a cap below the bucket read nothing at all (Huly QB-86).

<!-- src: qb/src/qb/io/transport/stcp.h:44-80 (the transport, its read), :92-95 (held_input), :106-109 (last_read_filled); qb/src/qb/io/async/io.h:7461-7468 (the dispatch it asks for), :7480-7490 (after a read), :2676, :5594 (start() asks once), :2700, :5625 (ready_to_read() too) -->

### A transport of one's own over the TLS socket

The io layer asks qb's own TLS socket for what TLS has to say: how a stream ends, what a call waits for, what
failed. A transport's socket that **derives** from `qb::io::tcp::ssl::socket` is that socket, and is
served as `transport::stcp` is. One that **holds** it as a member is a socket of the program's own:
the io layer asks none of its members, whatever they are called -- a class written before 3.4 may have a
`handshaking()` or a `close_notify()` that means something else. As before, the connector steps the socket
type it is given through that type's `handshake_status()`.

The record of a failure is the one thing such a wrapper can forward. It says so with a line,
`using tls_failure_type = qb::io::ssl::error;`, beside `tls_failure()` and `tls_failure_message()`.
Without that line the two members are not called, and a wrapper that says it is a TLS socket
(`is_secure()`, a constant, as on every socket of qb's) is told `std::errc::protocol_error`:

```cpp
class wrapped {
    qb::io::tcp::ssl::socket _tls;

public:
    static constexpr bool is_secure() noexcept { return true; }
    int  read(void *data, std::size_t size) noexcept { return _tls.read(data, size); }
    int  write(void const *data, std::size_t size) noexcept { return _tls.write(data, size); }
    int  disconnect() noexcept { return _tls.disconnect(); }
    void close() noexcept { _tls.close(); }
    bool is_open() const noexcept { return _tls.is_open(); }
    auto native_handle() const noexcept { return _tls.native_handle(); }
    int  set_nonblocking(bool on) noexcept { return _tls.set_nonblocking(on); }

    using tls_failure_type = qb::io::ssl::error; // <qb/io/tcp/ssl/error.h>: the two below are the record's
    std::error_code tls_failure() const noexcept { return _tls.tls_failure(); }
    std::string     tls_failure_message() const { return _tls.tls_failure_message(); }
};
class wrapped_transport : public qb::io::stream<wrapped> {
public:
    static constexpr bool is_secure() noexcept { return true; }
};
```

The async bases end such a connection as a plain one: `shutdown()` for one the object ends, with no
`close_notify` before it -- the program calls its socket's `close_notify()` first where the peer has to know that
the stream is whole --, the wrapper's `disconnect()` and `close()` for one the peer ended. Under
`pause_reading()` a first handshake waits for the resume. What a read leaves of a record inside the
session waits for the next octets of the socket, unless the transport says `holds_input` (above).

<!-- src: qb/src/qb/io/async/teardown.h:507 (forwards_tls_record), :527 (tells_tls_failures), :292 (tls_transport) -->

### SSL context helpers

Free functions in namespace `qb::io::ssl` (declared in `qb/io/tcp/ssl/socket.h`) build and
configure `SSL_CTX` objects.

```cpp
namespace qb::io::ssl {

SSL_CTX *create_client_context(const SSL_METHOD *method);

SSL_CTX *create_server_context(const SSL_METHOD *method,
                               std::filesystem::path cert_path,
                               std::filesystem::path key_path);

// Context configuration (each returns bool):
bool load_ca_certificates(SSL_CTX *ctx, const std::filesystem::path &ca_file_path);
bool load_ca_directory(SSL_CTX *ctx, const std::filesystem::path &ca_dir_path);
bool set_tls_protocol_versions(SSL_CTX *ctx, int min_version, int max_version);
bool configure_mtls_server_context(SSL_CTX *ctx,
                                   const std::filesystem::path &client_ca_file_path,
                                   int verification_mode = SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT);
bool configure_client_certificate(SSL_CTX *ctx,
                                  const std::filesystem::path &client_cert_path,
                                  const std::filesystem::path &client_key_path);
bool configure_dh_parameters_server(SSL_CTX *ctx, const std::filesystem::path &dh_param_file_path);
bool set_alpn_protos_client(SSL_CTX *ctx, const std::vector<std::string> &protocols);
bool set_alpn_protos_server(SSL_CTX *ctx, const std::vector<std::string> &protocols); // 3.3: kept on the context
// ... cipher lists, OCSP, ECDH, keylog, session caching, PHA, and more.

} // namespace qb::io::ssl
```
<!-- src: qb/src/qb/io/tcp/ssl/socket.h:57-372 (the whole `namespace qb::io::ssl` free-function block), :104 (create_client_context), :116 (create_server_context), :225 (set_alpn_protos_server), :370 (enable_post_handshake_auth_server) -->

`create_client_context` and `create_server_context` return `nullptr` on failure (for
example when the certificate or key file cannot be loaded). **The caller owns the returned
`SSL_CTX` and must release it with `SSL_CTX_free()`** — except when it is handed to a
`listener` via `init()`, which then owns and frees it.

Every file-path argument across these helpers — the certificate and key for
`create_server_context`, the CA file/directory for `load_ca_certificates` /
`load_ca_directory` / `configure_mtls_server_context`, the client certificate and key for
`configure_client_certificate`, and the DH parameters for
`configure_dh_parameters_server` — is a `std::filesystem::path`, not a raw `const char*`.
Each path is resolved through `qb::io::sys::resolve_resource()` before OpenSSL opens it: an
absolute path is used unchanged, while a relative path is looked up against the current
working directory first and then against the running executable's own directory. A server
shipped next to its `cert.pem` / `key.pem` therefore loads them regardless of the cwd it is
launched from.

**A name may be written in any alphabet** (since 3.4, Huly QB-1393), here, in `ssl::Context` and in QUIC's `tls_config`.
On Windows qb gives OpenSSL the name in UTF-8, which it opens first; a name the process's code page lacks used to throw
`std::system_error` out of calls that answer `false`, `nullptr` or `ok()`. A directory of authorities is the one name
OpenSSL has read by that page alone: one the page lacks is read whole when it is given, `<hash>.<n>` and `<hash>.r<n>`, so
a file added to it later is not seen. The reason a `Context` gives names its file in UTF-8 there. On POSIX a name is its
own octets, as before.

<!-- src: qb/src/qb/io/tcp/ssl/socket.cpp:209-223 (create_server_context), :225-329 (the four CA/client-cert helpers), :226 (load_ca_certificates), :238 (load_ca_directory), :291 (configure_mtls_server_context), :310 (configure_client_certificate), :433-437 (configure_dh_parameters_server) -->

## Building an SSL server

Inherit from the async SSL server alias, build a server context from the certificate and key
file paths, and hand it to the transport's listener before listening. The aliases (verified in
`qb/io/async.h`) are:

| Alias | Role |
| --- | --- |
| `use<T>::tcp::ssl::acceptor` | Accepts connections; you handle each accepted `ssl::socket`. |
| `use<T>::tcp::ssl::server<Session>` | Acceptor plus per-client `Session` management. |
| `use<T>::tcp::ssl::io_handler<Session>` | Session-management mixin for custom servers. |
| `use<T>::tcp::ssl::client<Server = void>` | Secure client session over `transport::stcp`. |

<!-- src: qb/src/qb/io/async.h:113-127 -->

```cpp
// src: qb/tests/io/system/tls/tls-text-roundtrip.cpp:86-135 (adapted)
#include <qb/io/async.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/ssl/socket.h>   // qb::io::ssl::create_server_context

using namespace qb::io;

class SecureServer;

// One session per accepted client. The transport is transport::stcp.
class SecureSession
    : public use<SecureSession>::tcp::ssl::client<SecureServer> {
public:
    using Protocol = qb::protocol::text::command<SecureSession>;

    explicit SecureSession(IOServer &server) : client(server) {}

    void on(Protocol::message &&msg) {
        *this << msg.text << Protocol::end;   // echo back, still encrypted
    }
};

class SecureServer
    : public use<SecureServer>::tcp::ssl::server<SecureSession> {
public:
    void on(IOSession &) { /* a new secure session was established */ }
};

void run_server(const std::filesystem::path &cert_path,
                const std::filesystem::path &key_path) {
    async::init();

    SecureServer server;
    // create_server_context returns nullptr on failure; the listener takes
    // ownership of the SSL_CTX and frees it on destruction.
    server.transport().init(
        ssl::create_server_context(TLS_server_method(), cert_path, key_path));

    server.transport().listen_v4(64384);   // 0 on success
    server.start();                        // begin accepting on the event loop

    while (true)
        async::run(EVRUN_ONCE);
}
```

The server-side handshake is driven by the async machinery as each connection is accepted;
you never call `SSL_accept` directly. The same holds for an object you start yourself on qb's TLS socket whose
handshake is not over, `io<>`, `input<>` or `output<>`, accepted or opened with `n_connect()`, whatever steps you
made of it before: it ends the handshake before anything is published. An `output<>` hears `eos` for its `start()` at once; when the socket
has no room for the handshake flight it sends, `eos` comes once that flight has left; the steps the peer's messages
ask for afterwards tell none. For listeners that need mTLS, protocol pinning, or
specific cipher policy, configure the context (or the listener's forwarding methods) before
`listen()`.

## Renewing the certificate while serving

A certificate expires; a server that must restart to present the renewed one drops every
connection it holds. Since 3.3 the listener takes a replacement context while it serves
(Huly QB-205):

```cpp
// src: derived from qb/src/qb/io/tcp/ssl/listener.h:123-151 (reload_context)
// On the server's own thread -- the actor or the loop that accepts -- once the files are renewed:
auto renewed = qb::io::ssl::Context::server(cert_path, key_path).alpn({"h2", "http/1.1"});
if (!server.transport().reload_context(renewed))
    QB_LOG_WARN("certificate renewal refused: " << renewed.error());   // the previous one still serves
```

- **The next accept presents it; every open connection keeps its own.** `accept()` mints each
  connection's `SSL` from the listener's context, and an `SSL` holds a reference on the `SSL_CTX`
  it came from. A connection accepted before the reload -- established, or with its handshake not
  yet run -- finishes with the previous certificate, and the previous context is freed with the
  last of them. Nothing is dropped, nothing is renegotiated.
- **A renewal that failed to load is refused.** `reload_context` returns `false` and changes nothing
  when the context is not `ok()`: missing files, or a certificate and key that do not match -- the
  half-finished renewal. The server goes on presenting the certificate it had; `init(Context)`, by
  contrast, installs whatever it is given and is meant for the setup before `listen()`.
- **Build the replacement whole.** The listener's raw setters (`configure_mtls`, `set_cipher_list`,
  `set_supported_alpn_protocols`, `enable_session_caching`, ...) wrote into the previous context, and a
  new one does not inherit them: give the replacement its ALPN, verification and cipher policy through
  `Context`, as the snippet does. Sessions resumed after the reload get a full handshake, since the
  session cache and the ticket keys belong to the new context.
- **One thread.** Call it where the listener accepts -- nothing synchronizes it with `accept()`, like
  every other member. Loading the files is the slow part and may run elsewhere: build the `Context`
  inside `co_await qb::io::async::offload(...)` and reload with the result. Never rewrite the served
  context in place through `native()` instead: copies of a `Context` share one `SSL_CTX`, possibly
  across cores, and an in-place change races every one of them.

A complete, runnable program lives in the corpus — `examples/02-io/13-tls-certificate-renewal.cpp`:
it renews a working copy of a certificate in two steps, holds a session open across the renewal,
and has a client that trusts only the renewed certificate refused before it and accepted after.
<!-- src: qb/src/qb/io/tcp/ssl/listener.cpp:50-58 (reload_context: refuses a falsy context, then swaps), :144, :160 (each accept overload mints its SSL from the current context); qb/src/qb/io/tcp/ssl/listener.h:130-137 (who keeps which context), :138-141 (the owning thread) -->

## Building an SSL client

The default client verifies the peer. Against a public CA-signed server, a plain
`connect_v4(host, port)` is sufficient. For a self-signed test fixture, opt out with
`set_insecure()` before connecting.

```cpp
// src: qb/tests/io/system/tls/tls-text-roundtrip.cpp:112-151 (adapted)
#include <qb/io/async.h>
#include <qb/io/protocol/text.h>

using namespace qb::io;

class SecureClient : public use<SecureClient>::tcp::ssl::client<> {
public:
    using Protocol = qb::protocol::text::command<SecureClient>;

    void on(Protocol::message &&msg) {
        // received a decrypted, framed message
    }
};

void run_client() {
    async::init();

    SecureClient client;

    // Local self-signed server on 127.0.0.1: opt out of the default
    // peer verification. Omit this line for a CA-signed endpoint.
    client.transport().set_insecure();

    if (SocketStatus::Done !=
        client.transport().connect_v4("127.0.0.1", 64384)) {
        throw std::runtime_error("could not connect to secure server");
    }

    client.start();
    client << "ping" << '\n';   // encrypted on the wire

    while (true)
        async::run(EVRUN_ONCE);
}
```

**Connecting by hostname sets SNI for you** — and overwrites anything you set beforehand.
`connect_v4` / `connect_v6` resolve the host and route it through `connect(endpoints, hostname)`
-- every address tried in order, the TLS set up once on the one that answered (3.3) -- and
`connect(uri)` does the same with `u.host()`; `setup_client_ssl` then assigns that host to the
cached SNI value. So this is all a verified client needs:

```cpp
SecureClient client;
if (SocketStatus::Done != client.transport().connect_v4("api.example.com", 443))
    throw std::runtime_error("TLS connect/verify failed");   // SNI + hostname check: automatic
```

`set_sni_hostname()` earns its place in the cases where no hostname reaches the socket: the
`connect(endpoint)` / `n_connect(endpoint)` overloads, whose `hostname` parameter defaults to
empty, and the Unix-domain entry points. Those are the connections where the chain is
validated but the **name is not**, so set it explicitly before connecting — or pass the
hostname to the overload that takes one.
<!-- src: qb/src/qb/io/tcp/ssl/socket.cpp:1256 (the cached SNI is overwritten with the connect hostname), :1047-1054 (connect_in), :1002-1021 (connect(endpoints, hostname)), :1116-1130 (connect(uri) supplies u.host()); qb/src/qb/io/tcp/ssl/socket.h:700 (the endpoint overload's empty default), :1279 (set_sni_hostname) -->

## Generating a test certificate

The framework's own SSL tests generate a self-signed certificate with OpenSSL. The exact
command (RSA-2048, `CN=localhost`, 365-day validity, with a `subjectAltName` so hostname
verification can pass for `localhost`) is:

```bash
# src: qb/tests/io/system/CMakeLists.txt:377-379
openssl req -x509 -newkey rsa:2048 -keyout key.pem -out cert.pem \
    -days 365 -nodes \
    -subj "/CN=localhost/O=QB Tests/C=US" \
    -addext "subjectAltName = DNS:localhost"
```

A self-signed certificate is rejected by a default (verifying) client; pair it with
`set_insecure()` on the client, or add the certificate to the client's trust store.

The `subjectAltName` is required, not a courtesy: the hostname check matches the certificate's
SAN, and from OpenSSL 4.1 the subject `commonName` is no longer consulted by default (RFC 9525;
`X509_CHECK_FLAG_ALWAYS_CHECK_SUBJECT` brings it back, and qb does not set it). A certificate
that names its host only in its CN verifies its chain and is then refused for its name.

## Pitfalls

- **The slice vanishes without OpenSSL.** If OpenSSL is not found, `QB_WITH_SSL` is forced
  `OFF`, the headers stop compiling, and the `use<>::tcp::ssl` aliases do not exist. Verify
  `QB_HAS_SSL` in the build configuration before depending on any of this.
- **Verification is on by default — including for an `SSL` handle you built yourself.**
  `init(SSL*)` does not exempt you: the socket applies `SSL_VERIFY_PEER` and hostname checking
  to your handle, replacing a `SSL_VERIFY_NONE` mode while retaining an already-installed callback.
  To keep a handle unverified, call `set_insecure()`; to keep your own policy branch, pass an `ssl::Context`
  instead of a raw `SSL*`.
- **`read()` returns `-1`, not `0`, when the peer shuts the TLS session down cleanly** — and
  `0` when OpenSSL merely wants more socket readiness. Do not carry `tcp::socket::read`'s
  convention across.
- **`disconnect()` sends `close_notify` since 3.4 — when the stream is whole.** A connection an
  async object ends with output still queued is cut, and gets none, whoever ended it; a peer that
  ended the session with its own alert is answered. `quiet_shutdown()` first restores the silent
  close for one socket.
- **`set_verify_callback` / `set_verify_depth` are silent no-ops before `connect()`.** They
  need a live `SSL` handle and return `false` without one. Every other pre-handshake setting
  is cached and replayed; these two are not.
- **Connecting by hostname sets SNI itself and discards a prior `set_sni_hostname()`.** Set
  it explicitly only for the `connect(endpoint)` / Unix-domain paths, where no hostname is
  supplied and the chain is validated without the name being checked.
- **Timed connect does not bound the handshake.** The timed `connect(ep, hostname, wtimeout)`
  overloads bound only the underlying TCP connect phase; the TLS handshake itself is not
  separately timed.
  <!-- src: qb/src/qb/io/tcp/ssl/socket.h:705, :731 (timed connect overloads); qb/src/qb/io/tcp/ssl/socket.cpp:1024-1044 (the timed connect over the addresses), :1075-1097 (the handshake, untimed) -->
- **`SSL_CTX` ownership splits by path.** A context from `create_*_context` is caller-owned
  and must be `SSL_CTX_free`d — unless it is passed to `listener::init()`, which then owns
  and frees it. A `Session` from `get_session()` is always caller-owned; release it with
  `free_session()`.
- **Use `stcp` for streaming, not raw `read()`.** OpenSSL may buffer decrypted data
  internally. `transport::stcp::held_input()` says what a read left there, and the async bases
  read it; the raw `socket::read()` says nothing, so a hand-rolled read loop can strand
  already-decrypted bytes.

## See also

- [Transports](./transports.md) — how `stcp` fits the stream/transport model.
- [Asynchronous I/O system](./async_system.md) — the event loop and `use<>` helpers.
- [Native QUIC transport](./quic_transport.md) — the alternative encrypted transport.
- [qb-io utilities](./utilities.md) — the OpenSSL-backed crypto toolbox that shares this dependency.
