<!-- Verified-against: qb 3.3.0 (C++20 default, C++23 supported) -->

# Versioning and compatibility

qb follows [Semantic Versioning 2.0.0](https://semver.org/), with the explicitly approved 3.3 and
3.4 source exceptions described below. The version is defined in
`cmake/qbConfig.cmake` (`QB_FRAMEWORK_VERSION`) and consumed by `project()` in `CMakeLists.txt` — that
file is the single source of truth, and every other version string in the tree is a copy of it.

**`main` is exactly the last release and `develop` is the next one.** `QB_FRAMEWORK_VERSION` is
the version of the latest tag on both branches: `develop` is the next version by content, not by
number, and a build from it advertises the last released version until the train bumps it. The
release train (`dev/agent/release-gate.sh --ship` in the development superproject) is the only
thing that bumps it, rolls the `[Unreleased]` section of [CHANGELOG.md](./CHANGELOG.md),
fast-forwards `main` and tags; the `[Unreleased]` section decides whether the next release is a
patch, a minor or a major.

The qbm modules (`qbm-http`, `qbm-pgsql`, `qbm-redis`) carry the framework version rather than
versions of their own. They are not standalone-configurable, so a module version can only ever mean
"the qb this was built against"; `project(qbm-<name> VERSION ...)` is kept in lockstep with
`QB_FRAMEWORK_VERSION`, and each module's `scripts/doc-lint.sh` fails if the two disagree whenever
both trees are visible.

## What each release level means

Given a version `MAJOR.MINOR.PATCH`:

- **PATCH** (`2.0.x`) — bug fixes, security fixes, documentation, and internal improvements. No
  source-breaking API changes.
- **MINOR** (`2.x.0`) — new, backward-compatible features. Existing code that compiles against `2.0` keeps
  compiling against `2.x`. New deprecations may be introduced (see below) but nothing already deprecated is
  removed, except for the approved 3.3 and 3.4 source corrections documented below.
- **MAJOR** (`x.0.0`) — changes that may require source edits, including removals of previously deprecated
  APIs.

## Source compatibility

Guaranteed within a major version, except for the explicitly approved corrections below.
Otherwise, code that compiles against `3.0` keeps compiling against every later `3.x`; changes
requiring a source edit wait for `4.0`.

What is promised is the call. A later `3.x` may add to a function a parameter that has a default value,
or an overload beside it: every call written before compiles, and does what it did. The address of a
function is not promised, since either addition changes its type or makes its name stand for several
functions. To hand a function of qb over, pass a lambda that makes the call.

The installed CMake package version file is generated with `COMPATIBILITY SameMajorVersion`, so
`find_package(qb 3.0)` accepts any installed `3.x` and rejects a different major. That check is
about *source*: it answers "is this qb new enough to compile my code?". It is not, and cannot be,
a statement about binaries — see the next section, and note in particular that a `find_package`
that succeeds can still be followed by a link failure.

### Approved 3.3 exception: Redis result-function addresses

The maintainer approved one limited source exception for the Redis C++20/C++23 result correction
(Huly QB-286). Its extraction helpers and result-dependent parser members became caller-side templates
so one translation unit cannot interpret another mode's `expected` result or select its inline body.
Ordinary calls retain their spelling. Taking an untyped address can require an explicit specialization:
`auto p = &qb::redis::extract_integer<>` instead of `&qb::redis::extract_integer`, and
`&qb::redis::parser::RespParser::parse<>` for the corresponding parser member.

Every other function keeps the rule above. Consumers rebuild as required below. Huly QB-1019 tracks restoring
the previous address syntax while preserving the real C++20/C++23 ABI separation and ordinary-path
performance; it does not block this accepted correction.

### Approved 3.3 exception: two Redis result types that could not carry a result

The maintainer approved changing the result type of two qbm-redis commands (Huly QB-652, QB-653).
`client_unblock` yielded `Reply<status>`, and its callback form took a `Reply<status>`; CLIENT UNBLOCK
answers an integer, `1` or `0`, which the `status` type cannot decode, so every call failed whatever
the server did. Both forms now yield `Reply<bool>`: `true` when the client was blocked.
`command_info` yielded `Reply<std::vector<std::map<std::string, std::string>>>`, whose decoder paired
neighbouring positions as string keys and values, failed on Redis 7 and later and on RESP3, and
dropped a failure's reason; both forms now yield `Reply<qb::json>`, one object per name with its
positions named and native types kept, `null` for an unknown name. Code that names the old type --
a callback parameter, a declared variable -- or reads its value is updated to the new one; code that
only tests `ok()` compiles unchanged.

### Approved 3.3 exception: a literal `nullptr` operand of `qb::string`

The maintainer approved one source change in `qb::string` (Huly QB-1002). Every member and operator
that takes a C string now reads a char array within its bounds, through a `const char (&)[N]` form
beside a pointer form deduced from `char const *` or `char *`, and a literal `nullptr` matches
neither. `append`, `+=`, `compare`, `find`, `rfind`, `starts_with`, `ends_with`, `contains`, `<`,
`>`, `<=`, `>=` and `operator+` given a literal `nullptr` no longer compile: each read it with
`strlen(nullptr)`, which is undefined behaviour. `==` and `!=` with `nullptr` are unchanged, and the
constructor, `assign` and `operator=` never accepted it. A null `const char *` held in a variable
still compiles and is still undefined, as it is for `std::string`.

### Approved 3.3 exception: complete actor identities

The maintainer approved the ActorId64 source correction for 3.3 (Huly QB-970 and QB-971),
subject to performance validation. This is an explicit exception to minor-release source
compatibility; rebuilding alone does not restore removed source syntax.

Actor identities now carry slot, core and incarnation generation in 64 bits. The public 32-bit
codec and implicit integer export are removed. Consumers storing an identity use `raw64()` and
`ActorId::from_raw(std::uint64_t)`; consumers testing for absence use `is_valid()` rather than a
numeric comparison with zero. A legacy 32-bit identity cannot recover its missing generation.
Do not truncate, reinterpret or silently resolve it to the current actor occupying a slot.

The slot accessor `sid()` returns `ActorSlotId`, a 32-bit storage type for a 24-bit slot; it is
not a 16-bit service tag. Use `slot()` for the slot and `service_tag()` for a service tag. A
logical `service_address(tag, core)` follows service replacement; an exact actor identity or
handle remains attached to one incarnation. Identities apply within one engine run, not as
persistent names or globally unique identities across runs or machines.

Rebuild the complete framework, modules and consumer object graph with coherent headers and
archives. The actor64 fingerprint rejects mixed layouts where its references are retained; it
does not define a portable wire format, migrate persistent data or certify separately linked
plugins. External storage or transport must define width, byte order and format version itself.
The installed `SameMajorVersion` package check does not encode these source exceptions: a
successful version check is not proof that an unmodified 32-bit consumer source compiles.

No source exception is approved for unrelated APIs. The train changes its version only through
the release procedure; this approval does not authorize a release, waive performance validation
or make ActorId64 a drop-in binary replacement.

### Approved 3.4 exception: functions that ask for memory are not `noexcept`

They ended the process when an allocation was refused, and throw `std::bad_alloc` now (Huly QB-1284; QB-1306 for the
engine and what an actor registers, QB-1292 for `CoroutineScheduler()` and `awaiter_base::register_suspended()`, QB-1248
for `uri::decode()` and `uri::encode()`). So do, in the modules, the functions of qbm-http that ask for some, the
non-const `Body::raw()` among them (Huly QB-1284, QB-1216), and those of qbm-redis that set a hook (Huly QB-1308). A
program that asserts their `noexcept`, or keeps one in a `noexcept` function pointer, drops the word.
`qb::dedup_map::contains()` is with them: it lets out what the hash or the equality of the key throws (Huly QB-1284).
[The migration guide](./readme/6_guides/migration_guide.md#part-6--from-33-to-34) lists them, and gives the edit for
each exception below.

### Approved 3.4 exception: a callback given by name is copied

The callback forms of `connect()` and `starttls_connect()`, and calls of the three modules, kept a reference to a
callback the caller named (Huly QB-1284). They keep a copy. One whose copy may not be the same callable no longer
compiles where it is given by name (Huly QB-1362): a `std::function`, a `mutable` lambda with a capture, a class that
cannot be copied, a class that shares itself, a polymorphic one that is not `final`, a CRTP base. `std::ref(cb)` shares
the callable; `std::move(cb)` hands over one that is not a part of a larger object. The message says which of the two
fits. A call that already copied in 3.3 takes any class, as it did.

### Approved 3.4 exception: the result of `qb::PubSub::subscribe()`

It returns `bool`, whether the subscriber will hear what is published, where it returned nothing (Huly QB-1284). A
pointer to that member names the new type; a call compiles unchanged.

### Approved 3.4 exception: a publish expression on an async UDP object is a temporary

`*this << x` is the datagram, sent when the expression ends (Huly QB-1284). `auto &r = *this << x;` no longer compiles.
Nor does `publish(text, n)`, a pointer to `char` and a count: `publish() << text << n` sends the two,
`qb::io::transport::udp::publish(text, n)` the `n` octets. In `*this << a << b`, a `b` for which the object's class has
an `operator<<` of its own is refused, since the datagram takes it: the datagram is given the text that operator writes,
or the operator is written as a template over its stream.

### Approved 3.4 exception: members of a program's class that qb would call by mistake

qb calls the member of a session, client or server class that has the name of one of its operations. It refuses now half
of a pair, such as a `pendingWrite()` without `write()`, a name that a QUIC session answers itself (Huly QB-1284), and
an `inactivity_timer_t` that names no timer of the session, or that a server session of qbm-http declares again (Huly
QB-1248). A class template on a private or protected client base, given a type it cannot be instantiated with, may no
longer compile: the base is made public (Huly QB-1284).

### Approved 3.4 exception: the parts of qb's awaiters, and a channel's select waiter

`channel<T>::register_select_waiter()` takes an entry that the caller owns (Huly QB-273), and
`task<void>::promise_type::scheduler_` is no pointer (Huly QB-1284). `cancellable_sleep_awaiter::state` and the members
that carried the waits of qb's awaiters, which no page named, are gone or have another type (Huly QB-1284). An awaiter
of a program's own that reads none of them compiles unchanged.

The last parameter of `pipeline_worker()`, `async_stream<T>::backpressure_fill_task()` and
`async_stream<T>::debounce_produce_task()` is a type of qb's own: a call compiles as it did, a pointer to one is
declared `auto` (Huly QB-1284). In qbm-redis, `await_suspend()` of a command's awaitable and of `connect()`'s is a
template, and `await_resume()` of the second is not `const` (Huly QB-1292): `co_await` is written as before.

### Approved 3.4 exception: the C names of the embedded event loop

The loop links its functions with the prefix `qb_`, so that a program may hold another libev (Huly QB-1139). A second
`extern "C"` declaration of one of them, in a unit that includes qb, is removed. So is, with clang, one that is used
before qb's headers, unless they come first.

### Approved 3.4 exception: OpenSSL before 3.0

The configuration of qb refuses OpenSSL older than 3.0, LibreSSL, BoringSSL and AWS-LC, with which it never compiled
(Huly QB-1213, QB-1262), and headers and libraries of two majors (Huly QB-1190). An installed qb reports itself not
found beside an OpenSSL of another major than its own (Huly QB-1256), or a libngtcp2 older than the one it was built
with (Huly QB-1284), where the program failed at its link or as it ran.

### Approved 3.4 exception: Microsoft's iterator checks in a Debug build

On Windows, qb is compiled in Debug at `_ITERATOR_DEBUG_LEVEL=0`, so that an event may hold a `std::vector` by value there
as in Release (Huly QB-1303). A static C++ library, or a source compiled outside qb's CMake targets, takes the same level.
Release does not change, and `-DQB_ENABLE_MSVC_ITERATOR_DEBUG=ON` keeps the checks.

### Approved 3.4 exception: new members at the end of a structure

A structured binding names the new members: of qb's `quic::event::connection_closed`, `quic::event::stream_closed` and
`qb::io::quic::backend_event` (Huly QB-1284), of qbm-pgsql's `connection_options` (Huly QB-1283) or `stats()` (Huly
QB-114), of qbm-redis's `stats()` (Huly QB-129, QB-902), or of qbm-http's `Http2GoAwayEvent` (Huly QB-1270),
`Http2StreamErrorEvent`, `event::disconnected`, `ws::CloseResult`, `RedirectOptions`, `RequestContext` or
`BatchRequestContext` (Huly QB-1284).

### Approved 3.4 exception: the parts of a temporary reply are values

In qbm-pgsql what `result()` gives of a temporary reply is the value itself (Huly QB-1307), and in qbm-redis so are
`error()`, `result()`, `value()`, `raw()` and `attributes()` (Huly QB-1308): each was a reference into a reply that ends
with the expression. A non-const reference bound to one no longer compiles: the reply is named first.

The member `_err` of a reply of qbm-pgsql holds an error only where there is one: `r.error().code` replaces
`r._err.code` (Huly QB-1284). `qb::pg::detail::message_tag` is an `int` with every compiler, where g++ and clang had
made it an `unsigned int` (Huly QB-1391): `static_cast<unsigned>(msg.tag())` replaces `unsigned{msg.tag()}`.

### Approved 3.4 exception: names qbm-http no longer has

`HeaderValidator::validate_request_pseudo_headers()` is gone (Huly QB-1195), and so is `detail::lower_header_name()` of
the HTTP/3 header (Huly QB-1191): the names it was given are lowercase already. `qbm::llhttp` is not installed: the
parser is inside the module, and a program that declares `http_execute()` itself includes `<qbm/http/vendor/llhttp.h>`
instead (Huly QB-1139). `PushPromiseFailureReason` has one more value, `PEER_HEADER_LIST_SIZE_EXCEEDED`, for a `switch`
that names each (Huly QB-1240).

`Http2ServerStream` has no member any more for the method, the target, the decoded fields and the last header block of
its request, which `assembled_request` holds, nor an `application_tracking_id` (Huly QB-1215).
`send_continuation_frames()` of an HTTP/2 protocol is private: `send_headers_with_continuation()` sends the whole block
(Huly QB-1284).

With `QB_STDOUT_LOGGING` and no `QB_WITH_LOGGING`, a `LOG_HTTP_*` macro is a statement, no longer an expression (Huly
QB-1283): it stands on a line of its own.

### Approved 3.4 exception: the clock of a breaker and of a limiter

`ask_guarded()` and `rate_limiter::acquire(ctx)` hand their `CircuitBreaker` and their limiter the monotonic clock,
where they handed `ctx.time()`, a date (Huly QB-1199). Every call compiles unchanged. A program that also calls
`allow()`, `on_failure()`, `on_abandoned()`, `try_acquire()` or `tokens()` itself on one of them gives it
`qb::mono_now()`. With a date beside the other clock, a breaker stays open or lets a call in at once, and a limiter
stops refilling or fills at once. Each of the five has a form that takes a `qb::mono_time` beside the one that takes
nanoseconds (Huly QB-1420): a pointer to one names its type, `auto` no longer does.

### Approved 3.4 exception: the callbacks and the ids of a cancellation token

`get_state()->callbacks` of a `cancellation_token` is a type of qb's own, no longer a `std::vector` (Huly QB-1284): a
program adds a callback with `on_cancel()` and takes it away with `remove_on_cancel()`. The id of a callback is a
`std::uint64_t`, as it was, and takes more than 32 bits from the first one: kept in an `int`, it removes nothing.

### Approved 3.4 exception: new names beside a program's own

qb's streams have new functions, `pause_reading()`, `resume_reading()`, `reading_paused()` (Huly QB-1270) and
`protocol_pass()` (Huly QB-1278). A class that has one of these names from another base too says which base it calls. A
callback of `connect()` that can take `(Socket &&, std::error_code const &)` is given the error (Huly QB-1284): a lambda
that takes any number of arguments, and is written for one, names that one. `event::disconnect_reason` (Huly QB-1283)
and the `kind` of `qb::io::quic::backend_event` (Huly QB-1284) have new values, for a `switch` that names each.
`report_abandoned_coroutine_frames()` takes the reason as a third argument (Huly QB-1246).

### Approved 3.4 exception: what an error ends

An exception that leaves a handler ends its connection, with `disconnect_reason::handler_error`, where for most handlers
it ended the process (Huly QB-1283). A UDP object, an acceptor, a `file_watcher` or a QUIC endpoint goes on. A program
that something restarts when it stops, stops itself at that reason.

An async UDP object goes on after a datagram longer than its buffer takes, or one that the system refuses to send, where
it ended (Huly QB-1284). `transport::udp::dropped_reads()` and `dropped_writes()` count these datagrams, and a `read()`
or a `write()` that meets one answers `qb::io::ErrDatagramDropped`.

A QUIC server asked for a stream of a connection it does not hold throws `std::runtime_error`, where it opened the
stream on its only connection (Huly QB-1284). `quic::event::connection_closed` tells the code and the reason that the
peer sent, where it told 0 and a fixed text; `code_space` says what the code is a code of (Huly QB-1284).

### Approved 3.4 exception: the connection string of qbm-pgsql, and `connect()` on a ready connection

Each part of a connection string is applied, or the string is refused (Huly QB-1283). What followed the `]` was ignored:
`?ssl_verify=full` there now verifies the certificate of the server. Refused are any other text after the `]`, but for
`channel_binding` and `require_auth`; a `?` before the `]`; an `=` in the host or the database; a string with no
`[database]` or no `]`; and an IPv6 address in brackets, which is written `::1:5432`. An `=` in the user or the password
is kept, where it was dropped.

`connect()` given a string or options, on a ready connection, answers `true` only if the session was made under the same
options, the alias aside; under others it answers `false` and keeps the session, where it answered `true` (Huly
QB-1283). `error::field_type_mismatch` is an `error::client_error` (Huly QB-1307): its `catch` comes first.

### Approved 3.4 exception: the requests of qbm-http's clients

On HTTP/1.1, `set_request_timeout()` covers a request from its push to its answer, where the wait behind other requests
and the wait for the answer each had it whole (Huly QB-1284): a program that queues requests raises it. On the three
clients, a request keeps the timeout in force when it is pushed, and a later one no longer reaches it (Huly QB-1284).

A request with a field that cannot be sent is answered `400`, and nothing of it is sent; the HTTP/2 client dropped the
field and sent the rest (Huly QB-1191). An HTTP/1.1 client destroyed while a `connect(cb)` waits calls `cb` with
`false`, and `connect(cb)` of an HTTP/3 client that is closing answers `true` and connects after the close (Huly
QB-1246).

### Approved 3.4 exception: the requests that qbm-http's servers read

The target `//host/path` is a path, which the router serves as `/host/path`, where `host` was read as the host (Huly
QB-1177). A chunk is judged by the size it declares, where 3.3 compared `max_chunk_size` with each piece read (Huly
QB-1248): one that declares more than the body may still take is answered `413`. `max_chunk_size` sets no limit by
default (Huly QB-1421); one that the program sets with `set_request_limits()` now holds, and a client of qb 3.3 sends a
chunked body as one chunk. A request line with no version, or with `HTTP/2.0`, is answered `505` (Huly QB-1186).
`Connection: close` wins over `keep-alive` and over `session::keep_alive(true)` (Huly QB-1248).

`parse_cookies()` leaves out a name without `=`, where it gave a cookie with no value, and keeps the other pairs of a
header with a malformed one (Huly QB-95). A field of a response whose value starts or ends with a space or a tab is
refused on HTTP/2 and HTTP/3, and the stream is reset (Huly QB-1191).

## Binary compatibility

**qb promises no binary compatibility between any two versions, in either direction, including
between `3.0.0` and `3.0.1`.** Every object file in a program — yours, qb's, and any static library
of your own that exposes a qb type — must be compiled against the same qb it links against.
Upgrading qb means rebuilding all of it. There is no drop-in replacement.

That is stronger than the usual "ABI stability is not guaranteed" disclaimer, and it is deliberate:
qb would rather be checked than trusted. **qb's own version is an axis of a link-time fingerprint**,
so the promise is enforced rather than merely documented. A consumer compiled against `3.0.0`
headers and linked against a `3.0.1` archive does not run and misbehave; it fails to link, naming
the version it was compiled with.

### What may change in a patch release

Everything except the source API. A patch release may change the layout of any type, the body of
any inline function or template, the size of any private member, and the order or identity of
anything not part of the documented public API. qb is a heavily templated, CRTP-based, partly
header-only framework: most of what a consumer compiles is qb's headers, so most changes are
layout-visible by construction. Several build options additionally change code generation on their
own — `QB_ENABLE_NATIVE_ARCH`, `QB_ENABLE_LTO`, `QB_ENABLE_FAST_MATH`, and any sanitizer.

### The fingerprint: six axes, enforced at link time

`src/qb/utility/abi.h` gives the archive one symbol per axis, named after the value **it** was
compiled with, and makes every consumer translation unit that parses a qb header reference one
symbol per axis named after the value **it** is being compiled with. Same configuration, the
references resolve; different configuration, the link fails and the undefined symbol names the axis.
There is no opt-out macro: each axis is a configuration in which the two sides are provably unsound
together, so the remedy is to rebuild qb, not to silence the check.

An axis qualifies only if a mismatch is simultaneously *possible* in a build that otherwise compiles,
*silent* under every tool, and *unsound*. Six qualify:

| Axis | Symbol | What differs when it is violated |
|---|---|---|
| qb version and identity layout | `qb_abi_version_M_m_p_actor64` | anything (see above) — and it is the axis that catches a consumer compiled with a hand-written `-I`/`-l` line instead of qb's CMake usage requirements |
| cache line | `qb_abi_cacheline_N` | `KNOWN_L1_CACHE_LINE_SIZE` re-lays out `qb::Event` and the coroutine frame pool |
| exceptions | `qb_abi_exceptions_[01]` | `-fno-exceptions` forks inline bodies the archive also defines |
| coroutine debug | `qb_abi_coroutine_debug_[01]` | `QB_DEBUG_COROUTINES` grows `task<T>::promise_type` |
| jthread source | `qb_abi_std_jthread_[01]` | a standard library without `__cpp_lib_jthread`, or `QB_COMPAT_FORCE_THREAD_FALLBACK`, resizes `qb::jthread` and moves every member after it in `qb::Main` and `qb::VirtualCore` |
| actor identity | `qb_abi_actor_id_64` | identities widen from 32 to 64 bits and change the event header layout; occupied header 16 to 24 bytes was measured on arm64, not asserted for every ABI; the token is fixed by source |

The following historical measurements used an installed `3.0.0` prefix (macOS 26 / arm64,
AppleClang 21), before the actor-identity layout token. One axis moved per row, everything else
held equal; the symbol names below describe that prefix, not the current actor64 archive:

```
consumer configuration                     result
-----------------------------------------  -------------------------------------------------------
3.0.0, cacheline 64, coro-debug off        LINK OK                                    <- control
qb 3.0.1  (patch bump)                     undefined: _qb_abi_version_3_0_1
qb 3.1.0  (minor bump)                     undefined: _qb_abi_version_3_1_0
qb 4.0.0  (major bump)                     undefined: _qb_abi_version_4_0_0
hand-written -I/-l, no usage requirements  undefined: _qb_abi_version_unknown__compile_with_qb_s_…
-DQB_DEBUG_COROUTINES                      undefined: _qb_abi_coroutine_debug_1
-DKNOWN_L1_CACHE_LINE_SIZE=128             undefined: _qb_abi_cacheline_128
-DQB_COMPAT_FORCE_THREAD_FALLBACK          undefined: _qb_abi_std_jthread_0
-fno-exceptions                            undefined: _qb_abi_exceptions_0
-DNDEBUG                                   LINK OK    (not an axis — see below)
-std=c++23                                 LINK OK    (not an axis — this probe does not exchange expected)
```

The C++23 row proves that the fingerprint permits that consumer, not that every public type has the
same representation. `qb::expected` uses qb's fallback when the standard-library implementation is
unavailable and aliases `std::expected` when it is available; its selector is not a fingerprint axis.
Redis constructs the result in caller-side templates and exchanges values and errors by reference with
its compiled helpers. Its inline parser uses distinct template symbols for the result implementation.
Those boundaries avoid exchanging a mode-dependent result object; they do not make its layouts equal.

On MSVC and clang-cl the same axes are additionally emitted as `#pragma detect_mismatch` records,
which the Microsoft linker reports as `LNK2038` naming **both** values. That pragma is an inert
no-op on Mach-O and ELF, so it is a bonus where it works and never the mechanism.


### Actor identity requires a coherent rebuild

The actor64 source layout adds `qb_abi_actor_id_64` and suffixes the version symbol with
`_actor64`, including the unknown-version diagnostic. Old headers therefore cannot resolve their
old version symbol in the new archive. The retained reference array also has a distinct name,
so mixed old/new consumer translation units cannot coalesce away one layout's references.
Rebuild the complete consumer/module graph with coherent headers and archives. These checks
validate fingerprint references; they do not convert event bytes, restore a lost generation,
validate general ABI compatibility or certify separately linked plugins.

### What the fingerprint does *not* protect

**It is a detector for six specific silent misconfigurations, not a general ABI checker.** It
compares qb's configuration against qb's configuration. It cannot see, and does not claim to see:

- **The compiler, or its version.** See the next section — this is the one with a worked example.
- **The standard library.** libstdc++ against libc++, or two libstdc++ versions, are ABI axes the
  standard libraries arbitrate with their own tags; qb does not duplicate that.
- **Standard-library hardening or debug modes** (`_GLIBCXX_DEBUG`, `_LIBCPP_HARDENING_MODE`, …).
- **`NDEBUG`** — deliberately excluded, and that exclusion is qb's obligation rather than yours.
  A consumer's `NDEBUG` comes from its own `CMAKE_BUILD_TYPE`, including the *unset* default, which
  defines none; a Debug consumer against a Release qb is a supported and CI-tested configuration, so
  fingerprinting `NDEBUG` would turn the default consumer configuration into a hard link failure.
  What qb owes in exchange is that no public type, member declaration or alignment in a shipped
  header is selected by `NDEBUG` (or `_DEBUG`/`DEBUG`, or the optimizer's level: `__OPTIMIZE__`,
  `__OPTIMIZE_SIZE__`, `__NO_INLINE__`) — the disagreement would be invisible to the
  linker *and* to `find_package`, surfacing as silent memory corruption. Two such splits existed and
  were removed in 3.0 (`qb::unordered_map`/`unordered_set`, and `qb::Event::id_type`). Two guards hold
  it, each for what it reads. [`scripts/check-abi-macro-split.py`](./scripts/check-abi-macro-split.py)
  reads the text of qb's own headers in CI: it refuses every line a conditional on a build-mode macro -- of its list,
  or under `_LIBCPP_`, `_GLIBCXX_` or `_MSVC_STL_` --, or on a macro derived from one, compiles -- a virtual function
  added under one among them --, every line that names `qb::debug` and every line whose `assert` argument writes
  (`++`, `--`, an assignment, read as its head says: it runs wherever NDEBUG is not defined), unless a reason is
  pinned; a value returned, a pragma, an include, a `#line`, `__COUNTER__` or what CMake writes in a template,
  written on a line such a conditional governs, is refused with no reason possible (one a macro's replacement holds
  is answered as any line is), and a header is refused whole where its reading and a compiler's are known to part
  (its head lists those texts, and what it may misread without refusing); not the vendored headers, nor a width
  another constant derived from them selects, which it does not follow. Since 3.4 the
  test `qb-core-test-unit-abi-layout-modes` compiles qb's headers with clang in seven modes, each a
  build (CMake's four configurations, the two debug macros and both at `-O0`, `-O2` without
  `NDEBUG`) and fails
  when a record they lay out differs between two of them -- its members' canonical types, the
  underlying type of every enumeration a member holds, its signedness too --, and when a record of qb's
  or of a library it vendors exists in some modes only -- a template specialization too, which a mode
  may select or which only those modes instantiate (an `assert`): the run cannot tell the two apart,
  and the second is cleared by instantiating in every mode each record the finding names --, and when
  an enumeration a record holds is reached by no probe (one C++ cannot name at namespace scope)
  ([`scripts/check-abi-layout-modes.py`](./scripts/check-abi-layout-modes.py)); it counts, without
  comparing, another library's record that some modes only instantiate. A template's body is laid
  out through an instantiation header of the test, with stub arguments, and the test's census -- the
  compiler's AST of the same compile -- fails it when a body of qb's headers that can hold storage
  (a data member, a base, a virtual function, an alignment) is laid out in no mode it is defined in
  (each laid out but the ones listed with the reason none can be). It cannot see a vtable, an enumeration held only through a pointer, a reference or a heap
  container (`std::vector<E>`), an enumerator's value, or a closure or local class a mode picks
  between two places of a function (the script's docstring lists what it does not see), and GCC and
  MSVC builds skip it. A default template argument is held too: for every class and alias template
  with one, the test writes a use that leaves the defaults out and fails where what it names -- the
  specialization, every argument as the compiler resolved it: the name the compiler mangles it by --
  is not the same in every mode, and lays each use that names a class out, its OWN record compared
  (a template with a pack: refused, how many arguments leave the defaults out cannot be told; a
  closure default: refused); a variable template's default is refused, and a function template's
  is not held -- a function has no layout here. Not held either: a record the default shapes that
  the use reaches only through a pointer, a container or a member template, and an enumeration a
  use names; where the mode reaches those through a conditional line, the text guard holds that
  line, and through an `assert`'s effect in a constant expression, neither guard does. Neither
  guard holds a width a template's argument selects in a specialization that no translation unit
  lays out.
  One residual is **open and stated rather than papered over**: `assert()` sites inside `inline` and
  template bodies in shipped headers mean two translation units that disagree about `NDEBUG` emit two
  bodies under one vague-linkage symbol, and object order alone decides which survives — so a
  mismatched consumer can silently lose an assertion. Do not mix `NDEBUG` across translation units;
  [the building guide](./readme/7_reference/building.md) says so where a user will hit it.
- **Optimization, LTO, `-march`, or sanitizers.** Matching those is your build system's job; no
  layout of qb's headers is selected by the optimizer's level (the two guards above).
- **Feature switches** (`QB_HAS_SSL`, `QB_HAS_QUIC`, `QB_HAS_COMPRESSION`, `QB_WITH_LOGGING`). These
  gate whole types rather than members of a type that exists either way, so a mismatch is a *compile*
  error, not silent corruption — and the genuinely silent case, a hand-written `-I`/`-l` consumer,
  is caught by the version axis.

### Mixing compilers is still your problem

The compiler is part of the "same configuration" requirement, not just the standard library, and the
fingerprint cannot check it. The worked example is real and is a 3.0 fix rather than a hypothetical:
clang appends the cxx11 ABI tag (`B5cxx11`) to the mangled name of a function-**local static** whose
type carries it, and gcc does not. A local static that the code treats as one shared object — a
sentinel compared by address, a cache whose identity matters — then exists twice in a mixed binary,
with no link-time diagnostic at all. In qb's case an empty `qb::unordered_map` created on one side
and destroyed on the other freed static storage (see *Fixed* in [CHANGELOG.md](./CHANGELOG.md)).

qb's own headers are clean of that class and the `ubuntu-abi-sentinel-sweep` CI job keeps them that
way — it compiles a probe with both compilers and diffs symbol names, and carries a negative control
so a green result means "the two compilers agree" rather than "the probe stopped instantiating".
**The guarantee stops at qb's surface.** Your own code and your other dependencies are not swept.
Build the whole program with one compiler.

Note also that macOS is structurally blind to this class: libc++ has no cxx11 tag, so a
macOS-only workflow cannot reproduce it however many configurations it tries.

### qb ships static-only

The installed prefix contains static archives and nothing else — `libqb-core.a`, `libqb-io.a`,
`libqev.a`, and one `.a` per qbm module. There is no shared build to consume: `SOVERSION` is set
exactly once in the whole tree and it is on the vendored event-loop fork, never on qb's own targets;
`QB_BUILD_SHARED_LIBS` exists but `BUILD_SHARED_LIBS` appears in no CI workflow, so a shared qb has
never been configured anywhere. Treat it as unsupported for the 3.0 series. What that implies:

- **Upgrading qb is a rebuild of your program, not a swap of a file.** This is the practical form of
  the no-binary-compatibility promise, and it is why the version axis is not an inconvenience: with
  static linkage there is no scenario in which replacing qb without recompiling was going to work.
- **No parallel installs.** Without `SOVERSION` there is no distro-style side-by-side of two qb
  versions in one prefix.
- **A few qb entities must exist exactly once per process** — the event type-id counter, the
  `ServiceActor` registry, the per-thread event loop and `VirtualCore`, the coroutine frame pool, and
  a null-object sentinel compared by address. They are vague-linkage entities that the dynamic linker
  coalesces across images, which `-fvisibility=hidden` would otherwise switch off; qb annotates them
  `visibility("default")` so a host executable plus a `dlopen`ed plugin that both statically link qb
  still share one of each. Without that annotation two event types silently receive the same id and
  the router sends them to the same slot. The annotation is empty on Windows, where a shared qb needs
  export-macro work first.

### Diagnosing a mismatch

1. The link error already names the axis and the value *your* translation unit was compiled with —
   for example `_qb_abi_cacheline_128`, `referenced from: qb::detail::abi_fingerprint_actor64 in main.o`.
2. The archive's side of the story needs no demangler and no qb source tree:

   ```sh
   nm -g <prefix>/lib/libqb-io.a | grep qb_abi
   strings <prefix>/lib/libqb-io.a | grep '^qb-abi '
   ```

3. A prebuilt prefix also records its configuration as a file — `share/qb/abi-fingerprint.txt`, read
   back out of the archive rather than re-derived, so it cannot drift from the artefact. Comparing two
   prefixes is a `diff`. See [INSTALL.md](./INSTALL.md).
4. **Consume qb through `find_package` or `add_subdirectory`.** A hand-written `-I`/`-l` line misses
   qb's usage requirements — not only the version, but the feature macros — and yields the
   `qb_abi_version_unknown__compile_with_qb_s_cmake_usage_requirements_actor64` symbol by design.

## Deprecation policy

When an API is superseded:

1. It is marked deprecated and documented in the [CHANGELOG](./CHANGELOG.md) under *Deprecated*, with the
   replacement.
2. It keeps working for the remainder of the current major series.
3. It may be removed only in the next major release, listed under *Removed*.

A migration path is provided for every removal. See, for example, the time-type change described in
[the migration guide](./readme/6_guides/migration_guide.md).

## Supported versions

**One series is maintained at a time: the latest minor of the current major.** When `3.0.0` is
released it becomes that series, and `2.6.x` stops receiving releases — including for fixes that
already exist on `develop`. There is no backport commitment to the previous major and no separate
long-term-support branch; this section will be updated if one is introduced.

That is a deliberate policy rather than an oversight, and it has a visible consequence worth stating
plainly: a fix merged after `2.6.0` was tagged is reachable only by moving to the next release, and
for `3.0.0` that means a major upgrade with the source-breaking changes listed under *Removed* in
[CHANGELOG.md](./CHANGELOG.md). Security fixes are the one place this could bite hardest, so
[SECURITY.md](./SECURITY.md) states the same policy in the same words rather than implying a
broader guarantee.

## C++ standard and toolchains

qb requires C++20 by default (`QB_CXX_STANDARD=20`, extensions off) and also supports
`QB_CXX_STANDARD=23` for newer standard-library implementations. CMake 3.24 is the minimum. Supported
compilers and platforms are listed in [INSTALL.md](./INSTALL.md). A change to the minimum required
standard or toolchain is treated as a breaking change and reserved for a major release.
