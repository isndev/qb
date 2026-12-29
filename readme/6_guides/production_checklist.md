# Production readiness checklist

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported)

A pre-deployment checklist for qb services: how to build a portable binary, configure TLS, cap resource use, wire logging and signal handling, run the test suite, and decide what to monitor.

**Prerequisites:** [Getting started](./getting_started.md), [Building from source](../7_reference/building.md) — **See also:** [CMake and dependencies](../7_reference/cmake_dependencies.md), [Performance tuning](./performance_tuning.md), [Resource management](./resource_management.md), [Error handling and resilience](./error_handling.md), [Testing](../7_reference/testing.md), [Core invariants](../7_reference/core_invariants.md), [qb-io invariants](../7_reference/io_invariants.md)

## Summary

A qb deployment is configured at three layers: the **build** (CMake options bake in CPU targeting, link-time optimization, and which features compile in), the **runtime** (TLS verification, per-connection message limits, idle latency, signal handling), and the **operations** (logging, tests, what to watch in production). This page walks each layer in checklist form. Every option, default, and invariant cited here is grounded in the framework's CMake files and headers; the inline `<!-- src -->` comments point at the source of truth so you can re-verify against your checkout.

Defaults are tuned for *development on the build host*. The most common production footguns — host-specific codegen (`QB_ENABLE_NATIVE_ARCH`) and TLS verification overrides — are called out explicitly below.

## 1. Build a portable binary

`QB_ENABLE_NATIVE_ARCH` is **`OFF`** by default, so a default build is already portable. Turning it **on** adds `-march=native` (or `-mcpu=native` where the check of `-march=native` fails, e.g. older Apple Clang on arm64; MSVC targeting x64 uses `/arch:AVX2`), and a binary built that way may execute illegal instructions on an older or different CPU. Check it explicitly before shipping: the `release-native` and `benchmarks` presets turn it on. Where both checks fail, qb warns and keeps the compiler's default target; the warning is the one section 2 describes for `-flto`.

<!-- src: qb/cmake/qbConfig.cmake:144-152 (QB_ENABLE_NATIVE_ARCH declared OFF, with the rationale), qb/cmake/qbCompiler.cmake:366-367 (MSVC /arch:AVX2), :395-409 (-march=native, -mcpu=native fallback) -->

For any binary that ships to a machine other than the one that built it — a container image, a release artifact, a fleet with mixed CPU generations — turn native targeting **off**:

```bash
# Portable release: conservative CPU baseline, runs on any host of the same ISA family.
cmake -DCMAKE_BUILD_TYPE=Release -DQB_ENABLE_NATIVE_ARCH=OFF -B build
cmake --build build --parallel
```

With `QB_ENABLE_NATIVE_ARCH=OFF` and `QB_ENABLE_OPTIMIZATIONS=ON` (the default), GCC/Clang fall back to a portable baseline: `-march=x86-64` on x86-64, `-march=armv8-a` on non-Apple ARM64. On Apple Silicon the toolchain already targets the native CPU, so qb deliberately does *not* force a generic baseline there (forcing `armv8-a` would lose LSE atomics).

<!-- src: qb/cmake/qbCompiler.cmake:410-420 (portable baseline: -march=armv8-a on non-Apple ARM64, -march=x86-64 on x86-64; Apple Silicon deliberately left alone) -->

A ready-made preset wraps the same configuration:

```bash
cmake --preset release-portable   # Release + QB_ENABLE_NATIVE_ARCH=OFF
```

All shipped presets (including `release` and `release-lto`) inherit the hidden `base` preset, which sets `QB_ENABLE_NATIVE_ARCH=OFF` — so `cmake --preset release` is portable. So is a raw `cmake -D...` build with no preset: the option itself is declared `OFF` (`qb/cmake/qbConfig.cmake:152`). Use `release-native` to opt into host-tuned codegen.

<!-- src: qb/CMakePresets.json (release-portable, release-native, release) -->

> If you must build native (single-tenant box, you control the hardware), pin the CPU model in your deployment manifest so a hardware swap does not silently break the binary.

**Checklist**

- [ ] Distributable artifact built with `QB_ENABLE_NATIVE_ARCH=OFF` (or the `release-portable` preset).
- [ ] `CMAKE_BUILD_TYPE=Release` (or `RelWithDebInfo` if you keep symbols for crash triage).
- [ ] Leave `QB_ENABLE_FAST_MATH=OFF` (default) unless you have audited every floating-point path — it breaks IEEE-754 compliance.

<!-- src: qb/cmake/qbConfig.cmake:153 (QB_ENABLE_FAST_MATH OFF), qb/cmake/qbCompiler.cmake:361-363 (MSVC /fp:fast), :376-382 (GCC/Clang -ffast-math) -->

## 2. Link-time optimization

`QB_ENABLE_LTO` is **`OFF`** by default. Enabling it adds `-flto` (plus `-fuse-linker-plugin` on GCC) on GCC/Clang Release builds, and `/LTCG` on MSVC. LTO can improve runtime performance at the cost of longer link times; it is orthogonal to native targeting, so it composes with a portable build.

<!-- src: qb/cmake/qbConfig.cmake:143 (QB_ENABLE_LTO OFF), qb/cmake/qbCompiler.cmake:424-452 (LTO block) -->

```bash
cmake --preset release-lto                       # Release + QB_ENABLE_LTO=ON
# or combine with a portable baseline:
cmake -DCMAKE_BUILD_TYPE=Release -DQB_ENABLE_LTO=ON -DQB_ENABLE_NATIVE_ARCH=OFF -B build
```

LTO flags are only applied to the `Release` configuration. `-flto` is asked of the toolchain first, by a try-compile built with `CMAKE_CXX_FLAGS` and the flags of the configuration `CMAKE_TRY_COMPILE_CONFIGURATION` names (none where it names none under Unix Makefiles or Ninja, Debug's under Xcode and Ninja Multi-Config, measured; Visual Studio was not: not the Release flags the build is given) and linked, unless a toolchain file sets `CMAKE_TRY_COMPILE_TARGET_TYPE` to `STATIC_LIBRARY`; where that check fails qb emits a warning and continues without the flag rather than failing the build. The warning says that the CHECK failed, never that the compiler lacks the switch: CMake's check answers no where its try-compile fails or prints a line one of CMake's patterns matches, so a flag of your own that the compiler warns about (`-DCMAKE_CXX_FLAGS=-falign-jumps=64` under clang) fails it too -- and then the same check of no switch at all fails, which the warning says. It names the log of the try-compile and the way through once that log is read: `-DQB_HAS_LTO_FLAG=ON` (`-DQB_HAS_MARCH_NATIVE=ON`, `-DQB_HAS_MCPU_NATIVE=ON` for native targeting) configures without asking, and `-UQB_HAS_LTO_FLAG` (the entry the warning names) or `cmake --fresh` asks again -- unless a toolchain file, a file CMake includes around `project()` (among them `CMAKE_PROJECT_INCLUDE`, `CMAKE_PROJECT_INCLUDE_BEFORE`, `CMAKE_PROJECT_<NAME>_INCLUDE` and its `_BEFORE`, `CMAKE_PROJECT_TOP_LEVEL_INCLUDES`, and the `CMAKE_USER_MAKE_RULES_OVERRIDE` file and its `_<LANG>` twin) or your project sets the entry itself (a normal variable hides the cache entry; a `FORCE`d one is written again at every configure): the warning then says so, and the way is to change it there.

<!-- src: qb/cmake/qbCompiler.cmake:438-450 (Release-only -flto + failed-check warning) -->

**Checklist**

- [ ] Decide on LTO per service. Measure: the win is workload-dependent, and the link-time cost is real for large module sets.
- [ ] If you enable LTO, run the full test suite against the LTO build, not only the default build — optimization changes can surface latent undefined behavior.

## 3. TLS configuration

TLS lives in `qb-io` and is gated by `QB_WITH_SSL` (default **`ON`**, backed by OpenSSL via `find_package`). If OpenSSL is not found at configure time, `QB_WITH_SSL` is forced **OFF** and the SSL transports compile out — so confirm the feature is actually enabled in your production build, not silently dropped.

<!-- src: qb/cmake/qbConfig.cmake:160 (QB_WITH_SSL ON), qb/cmake/qbDependencies.cmake:130-161 (OpenSSL probe; QB_WITH_SSL forced OFF when absent) -->

Verify with the configuration banner the build prints, or check that `QB_WITH_SSL=1` is in the compile definitions — since 3.2 that definition is emitted after the OpenSSL probe, so it agrees with the banner (until then a host without OpenSSL compiled with `QB_WITH_SSL=1` while the banner said `SSL: OFF`).

<!-- src: qb/cmake/qbDependencies.cmake:669-671 (QB_WITH_SSL=1 compile def, after the probe), qb/cmake/qbConfig.cmake:588-620 (configuration banner; the SSL line is :615) -->

### Client connections are secure by default

When `qb-io` builds the client `SSL_CTX` itself — the usual `connect()` / `n_connect()` / async-connector path — it is secure by default: it loads the system trust store, enables `SSL_VERIFY_PEER`, and checks the server certificate against the target hostname (or IP). The `_verify_peer` member starts `true`.

<!-- src: qb/src/qb/io/tcp/ssl/socket.h:418 (_verify_peer = true), :1312-1331 (set_insecure / secure-by-default doc), :1337 (verify_peer) -->

The production hazard is the opt-out. `set_insecure()` clears verification (it is meant for self-signed certs in tests, externally-handled pinning, or trusted private channels) and removes protection against man-in-the-middle attacks. Audit your codebase before shipping:

```bash
# No call to set_insecure() should survive into a production build.
grep -rn "set_insecure" your_service/ qbm/
```

Adopting an externally-created `SSL` handle via `init(SSL*)` transfers ownership but does not freeze its verification policy. On a fresh qb socket, the later client setup still applies qb's secure default: `SSL_VERIFY_PEER` plus hostname verification. qb passes a null callback while setting that mode; by the OpenSSL `SSL_set_verify` contract, this retains any callback already installed on the handle. A socket already bound to a qb `Context` keeps that context's policy.

<!-- src: qb/src/qb/io/tcp/ssl/socket.cpp:798-812 (adoption), :871-889 (policy branches), :1258-1262 (connect-time application), :718-721 (null callback) -->

### Server contexts

Server-side TLS is built explicitly. `qb::io::ssl::create_server_context(method, cert_path, key_path)` constructs a context from a certificate and key; for mutual TLS, `configure_mtls_server_context(ctx, client_ca_file_path)`, or `listener::configure_mtls(client_ca_file_path)`, requires a client certificate that this authority issued (since 3.4, Huly QB-1384: `verification_mode` defaults to `SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT`). `SSL_VERIFY_PEER` written as the mode makes the certificate optional: a client that presents none is served, and one that presents a certificate this authority did not issue is refused. On a `Context` the two are `VerifyMode::peer_require` and `VerifyMode::peer`.

<!-- src: qb/src/qb/io/tcp/ssl/socket.h:104 (create_client_context), :116 (create_server_context), :179 (configure_mtls_server_context) -->

### What a TLS connection's end tells (3.4)

Since 3.4 a TLS connection's end is told with the error of the call that failed — never as the clean end it was not, never with a teardown call's error (see the SSL transport page). A server sees it first, at the ends a public TLS port meets every day, each told reason 0 and no error by 3.3.0: plain HTTP sent to the TLS port, `error_code` in "qb.ssl" ("http request"); a connect and a FIN with no octet — a load balancer's health check — and a client that leaves without `close_notify`, `qb::io::ssl::error::stream_truncated`; a client that resets, ECONNRESET; a client that ends the handshake with its `close_notify`, `handshake_not_completed`. Log them at the level that suits the port: a server has nothing to recover from a truncation — its peer left. Compare `error_code` with the named values, never its text: an alert's text differs by OpenSSL version. A client that connects through the async connector reads why a connect failed in the never-open socket its callback is handed (`tls_failure()`), or in its awaiter's `error()`; the thread's last error there is the connect's own.

<!-- src: qb/src/qb/io/tcp/ssl/error.h:51-70 (error), qb/src/qb/io/tcp/ssl/socket.cpp:1965-1982 (handshake_failed_), qb/src/qb/io/async/tcp/connector.h:423 (deliver_failed), :1441 (error) -->

These functions take `std::filesystem::path` arguments (certificate, key, CA file, CA directory, DH parameters, client certificate). Each filesystem path is resolved through `qb::io::sys::resolve_resource()`: an absolute path is used unchanged, while a relative path is looked up first against the current working directory and then against the running executable's own directory. A binary shipped with its certificates next to it therefore finds them from any working directory, while an absolute deploy path is honoured verbatim. (URL/URI and wire paths are unaffected — those remain `std::string`.)

<!-- src: qb/src/qb/io/system/file.h:370-390 (self_path / self_dir / resolve_resource) -->

After a handshake completes you can introspect the live connection — `get_negotiated_tls_version()`, `get_negotiated_cipher_suite()`, `get_alpn_selected_protocol()`, `get_peer_certificate_chain()` — to log or assert the negotiated parameters.

<!-- src: qb/src/qb/io/tcp/ssl/socket.h:1138 (cipher suite), :1144 (tls version), :1150 (alpn), :1230 (peer cert chain) -->

### Windows server bind: exclusive, not reusable

When a server binds its listening port (`socket::pserve`), the address-reuse option differs by platform. POSIX sets `SO_REUSEADDR` so a restarted listener can rebind a port whose previous connections still linger in `TIME_WAIT`. **Windows does not** — there `SO_REUSEADDR` has hijack semantics (a bind to an in-use port *succeeds* but is silently shadowed by the existing socket, so the new listener never accepts). qb instead sets `SO_EXCLUSIVEADDRUSE` on Windows: an in-use bind fails fast with `WSAEADDRINUSE`, and no other process can hijack the port. Windows already permits rebinding `TIME_WAIT` ports with no option set, so this loses nothing. The behaviour is fully internal and guarded by `#ifdef _WIN32`; no application change is required, but be aware that on Windows a second instance bound to the same port fails at bind rather than starting silently broken.

<!-- src: qb/src/qb/io/system/sys__socket.cpp:505-556 (socket::pserve), qb/src/qb/io/system/sys__socket.cpp:527-531 (the _WIN32 SO_EXCLUSIVEADDRUSE / POSIX SO_REUSEADDR fork) -->

**Checklist**

- [ ] Confirm `QB_WITH_SSL=1` is in the production build (OpenSSL was found at configure time).
- [ ] No stray `set_insecure()` calls in shipped code paths.
- [ ] Certificate and key paths resolve at deploy time (relative paths resolve against the cwd then the executable's directory via `resolve_resource`; absolute paths are used verbatim); certificate rotation is operationalized: after each renewal the server calls `listener.reload_context(...)` (3.3) on its own thread -- no restart, no dropped connection -- and alerts when it returns `false` (the renewed files failed to load; the previous certificate still serves). See [Renewing the certificate while serving](../3_qb_io/ssl_transport.md#renewing-the-certificate-while-serving).
- [ ] If only clients with a certificate may connect, the mode requires one: `VerifyMode::peer_require` on a `Context`, or the default of `configure_mtls()` and `configure_mtls_server_context()`. With `VerifyMode::peer` or `SSL_VERIFY_PEER` alone the certificate is optional, and the program checks itself whether there is one.
- [ ] On Windows, expect a second instance bound to an in-use port to fail at bind (`SO_EXCLUSIVEADDRUSE`), not start shadowed.

## 4. Resource limits

qb caps inbound work per connection to resist oversized-message denial of service.

### Per-message size limit

Each protocol-driven I/O component starts with `_max_message_size` set to `QB_MAX_MESSAGE_SIZE` (**100 MiB** by default). A larger frame marks the protocol invalid and disconnects with reason `-2` ("message too large").

<!-- src: qb/src/qb/io/config.h:174-176 (QB_MAX_MESSAGE_SIZE = 100 MiB), qb/src/qb/io/async/io.h:2110,2490,4847 (_max_message_size members), :3153-3159,:6436-6442 (reason -2, message too large) -->

100 MiB is generous for most services. Lower it per component to match the largest legitimate message you accept:

```cpp
// Inside your session/protocol setup. 1 MB cap for a small-frame protocol.
this->set_max_message_size(1 * 1024 * 1024);
```

You can read the active limit back with `max_message_size()`. Setting it too low rejects legitimate traffic; too high re-opens the DoS surface — size it to the workload.

<!-- src: qb/src/qb/io/async/io.h:2868-2871 (max_message_size), :2895-2896 (set_max_message_size); the second copy lives on the bidirectional base, :5902-5904, :5928-5929 -->

The framework also defines input/output buffer ceilings in the same header for the same reason; see [config.h](../../src/qb/io/config.h) for `QB_MAX_MESSAGE_SIZE` and the buffer-limit macros, all overridable at compile time with `-D`.

<!-- src: qb/src/qb/io/config.h:164-265 -->

### Connection and event-loop ceilings

`qb::io::event::Config` defines compile-time `constexpr` hints — a default poll timeout of 100 ms, a 64-event-per-poll batch, and a `MAX_CONNECTIONS` value of 10000 — but these are **not** wired into the event loop or the accept path; nothing in the framework reads them. The header itself describes `MAX_CONNECTIONS` as "a conceptual maximum ... a soft limit or a hint for sizing internal structures, rather than a hard enforced limit." The real per-handler connection cap is `QB_DEFAULT_MAX_SESSIONS` (default `0`, unlimited), settable at runtime with `set_max_sessions()`; beyond that, OS fd limits apply.

<!-- src: qb/src/qb/io/system/ev_config.h:44-82 (unenforced constants), qb/src/qb/io/config.h:223-236 (QB_DEFAULT_MAX_SESSIONS), qb/src/qb/io/async/io_handler.h:930 (set_max_sessions) -->

### Idle latency vs. CPU

Each `VirtualCore` runs a busy loop by default. `CoreInitializer::setLatency(qb::duration)` controls the trade-off:

- `qb::duration::zero()` (the default) — low-latency mode: the core spins, consuming a full CPU on its assigned core.
- `latency > 0` — the core may sleep up to that duration when idle, a second at most per park (since 3.4: a `Main::stop()` lands within it), cutting CPU use at the cost of worst-case event-handling latency. A core that owns active qb-io watchers sleeps inside its io loop, so sockets and io timers still wake it at poll latency and `latency` only caps the park; a core with no io watchers sleeps on its mailbox condition variable and wakes only for a producer's event or the timeout.

<!-- src: qb/src/qb/core/Main.h:295-318 -->

```cpp
// src: derived from qb/src/qb/core/Main.h (CoreInitializer API)
#include <chrono>
#include <qb/main.h>

int main() {
    qb::Main engine;

    // Core 0: trade a little latency for far lower idle CPU on a multi-tenant host.
    // setLatency takes a qb::duration (std::chrono::nanoseconds); any chrono
    // duration converts implicitly.
    engine.core(0).setLatency(std::chrono::microseconds{200});

    // ... addActor<...>(0, ...) ...
    engine.start();   // installs signal handlers, spawns one jthread per core
    engine.join();
    return engine.hasError() ? 1 : 0;
}
```

For a busy server every active core at zero latency pins a CPU; on a shared or oversubscribed host, a small non-zero latency is usually the right default. See [Performance tuning](./performance_tuning.md) for sizing guidance.

**Checklist**

- [ ] `set_max_message_size()` tightened per protocol to the largest legitimate frame.
- [ ] Idle latency chosen deliberately: zero only on dedicated cores you can afford to burn.
- [ ] OS-level limits (file descriptors, memory cgroup) sized above the connection count you expect; cap concurrent sessions per handler with `set_max_sessions()` (`QB_DEFAULT_MAX_SESSIONS` is `0` / unlimited by default). The `MAX_CONNECTIONS` constant is an unenforced sizing hint, not a runtime ceiling.

## 5. Logging

Logging is gated by `QB_WITH_LOGGING` (default **`ON`**), which defines `QB_WITH_LOGGING=1` and compiles in the nanolog-backed `qb::io::log` API. When the option is off, the `qb::io::log` namespace (init/setLevel/Level) is not available. The `LOG_*` macros remain defined — as a `qb::io::cout()` fallback when `QB_STDOUT_LOGGING` is set, otherwise as no-ops.

<!-- src: qb/cmake/qbConfig.cmake:159 (QB_WITH_LOGGING option), qb/cmake/qbConfig.cmake:513-515 (QB_WITH_LOGGING=1 compile def), qb/src/qb/io.h:40-89 (the QB_WITH_LOGGING-guarded qb::io::log namespace) -->

Initialize logging once at startup, before any logging call. `init` takes the log-file path and a roll size in megabytes (default 128):

```cpp
// src: derived from qb/src/qb/io.h (qb::io::log)
#include <qb/io.h>

int main() {
#ifdef QB_WITH_LOGGING
    qb::io::log::init("/var/log/myservice/app.log", /* roll_MB = */ 128);
    qb::io::log::setLevel(qb::io::log::Level::WARN);   // production: WARN and above
#endif
    // ... engine setup ...
}
```

`setLevel` sets the minimum severity recorded; messages below it are dropped. The level enum, lowest to highest, is `DEBUG, VERBOSE, INFO, WARN, CRIT`. A translation unit that defines `DEBUG` (Xcode's Debug configuration: `DEBUG=1`) cannot write `Level::DEBUG` -- the macro rewrites it --: it names that level `nanolog::log_level_debug`, a `qb::io::log::Level`, as `QB_LOG_DEBUG` and qb's own sources do (3.4, Huly QB-1284).

<!-- src: qb/src/qb/io.h:64 (setLevel), :79-84 (the level enum), :87 (init) -->

Two related options affect diagnostics rather than the file logger: `QB_STDOUT_LOGGING` (default **OFF**) enables a stdout fallback, and `QB_DEBUG_ACTOR` (default **OFF**) enables actor debugging output. Leave both off in production unless you are actively debugging.

<!-- src: qb/cmake/qbConfig.cmake:198-199 (QB_DEBUG_ACTOR / QB_STDOUT_LOGGING options), :525-530 (compile defs) -->

`qb::io::cout()` is a thread-safe console wrapper, but the header itself notes that production code should prefer the logging system over direct console output.

<!-- src: qb/src/qb/io.h:104-107 (the prefer-logging note, then class cout) -->

**Checklist**

- [ ] `QB_WITH_LOGGING=ON` in the production build (it is the default; confirm it was not disabled).
- [ ] `qb::io::log::init(...)` called exactly once before the engine starts.
- [ ] Production log level set to `WARN` (or `INFO` if you need request-level visibility); `DEBUG`/`VERBOSE` are noisy and slow.
- [ ] `QB_STDOUT_LOGGING` and `QB_DEBUG_ACTOR` left OFF.
- [ ] Log file path is writable, on a volume with rotation/retention; the roll size matches your retention policy.

## 6. Signal handling

`qb::Main::start()` installs handlers for **both** `SIGINT` and `SIGTERM` automatically (in both async and synchronous modes), before it launches its cores: a signal that arrives while the engine starts already shuts it down (Huly QB-1070). The handler is async-signal-safe: it bumps that signal's own generation and a global `_signal_generation` counter that each `VirtualCore` polls every loop iteration — one `SignalEvent` per signal raised, so a signal raised after a `SIGTERM` can never hide it — and the write is observed within the configured mailbox latency and the engine shuts down gracefully.

<!-- src: qb/src/qb/core/Main.cpp:536-547 (onSignal), :1026-1036 (install_default_signals registers SIGINT + SIGTERM), :898 (start(): installed before any core is launched, both modes) -->

On POSIX the handler is installed with `sigaction` (no `SA_RESETHAND`, with `SA_RESTART`), so a *second* `SIGINT` still triggers the graceful path rather than the historical System-V behavior of resetting to default and terminating the process. On Windows, `std::signal` is used.

<!-- src: qb/src/qb/core/Main.cpp:983-1001 (install_signal incl. comment + sigaction body) -->

`SIGINT` and `SIGTERM` need no explicit registration. To receive an additional
platform signal such as `SIGHUP`, register it after constructing the engine and
handle its `qb::SignalEvent` in the actor that owns the requested action:

```cpp
// src: derived from qb/src/qb/core/Main.cpp (signal API)
#include <qb/main.h>
#include <csignal>

int main() {
    qb::Main engine;
    // ... configure cores and actors ...

#ifdef SIGHUP
    qb::Main::registerSignal(SIGHUP);    // actors may handle this extra signal
#endif
#ifdef SIGPIPE
    qb::Main::ignoreSignal(SIGPIPE);     // ignore broken-pipe (SIG_IGN)
#endif

    engine.start();
    engine.join();
    return engine.hasError() ? 1 : 0;
}
```

The three signal entry points are static and `noexcept`: `registerSignal(signum)` routes the signal to the graceful-shutdown handler, `unregisterSignal(signum)` restores the OS default disposition (`SIG_DFL`), and `ignoreSignal(signum)` sets `SIG_IGN`.

<!-- src: qb/src/qb/core/Main.cpp:1046-1059 (registerSignal / unregisterSignal / ignoreSignal) -->

> **Both** `SIGINT` and `SIGTERM` are registered automatically by `start()`, so the signal most container runtimes and service managers send on shutdown already gets the graceful drain — you do not need to register it. `registerSignal()` is for the non-terminal signals (`SIGHUP`, `SIGUSR1`, …), which are delivered as a `qb::SignalEvent` but do **not** kill anything unless you override `on(qb::SignalEvent &)`.

`qb::Main::stop()` is async-signal-safe. It raises the SIGINT generation. The destructor requests a stop through `std::stop_source`. `join()` waits for workers and disposes of residual mailbox events. It does not request a stop.

<!-- src: qb/src/qb/core/Main.cpp:937-946 (stop) -->

**Checklist**

- [ ] Default `SIGINT`/`SIGTERM` shutdown tested; register and handle only additional signals you use.
- [ ] `SIGPIPE` ignored if you do raw socket writes that could hit a closed peer.
- [ ] Shutdown drains in-flight work within your orchestrator's grace period (tune `setLatency` so the signal generation is observed promptly).

## 7. Run the tests

qb ships a GoogleTest suite registered with CTest (`qb_add_test`). Build with tests enabled, then run CTest from the build directory.

<!-- src: qb/readme/7_reference/testing.md -->

```bash
# Configure with tests on (default for the dev/debug presets), build, then test.
cmake --preset dev
cmake --build build/dev --parallel
ctest --test-dir build/dev --output-on-failure
```

Before shipping, also run the suite under sanitizers — this is where memory-safety and data-race regressions surface. The `sanitize` preset configures AddressSanitizer + UndefinedBehaviorSanitizer; `sanitize-thread` configures ThreadSanitizer. Both instrument every qb / qbm / test target and their link step (the `QB_SANITIZE` flags apply regardless of `CMAKE_BUILD_TYPE`, though these presets configure a Debug build).

<!-- src: qb/CMakePresets.json:104-121 (sanitize, sanitize-thread), qb/cmake/qbCompiler.cmake:470-479 (QB_SANITIZE applied to every qb/qbm/test target, regardless of build type) -->

```bash
cmake --preset sanitize          # ASan + UBSan
cmake --build build/sanitize --parallel
ctest --test-dir build/sanitize --output-on-failure

cmake --preset sanitize-thread   # ThreadSanitizer (data races)
cmake --build build/sanitize-thread --parallel
ctest --test-dir build/sanitize-thread --output-on-failure
```

`QB_SANITIZE` adds `-fno-sanitize-recover=all`, so the first error aborts — CI-friendly. Note that sanitizers are incompatible with `QB_WITH_PROFILING`: enabling both warns at configure time because tcmalloc/gperftools intercept the same hooks.

<!-- src: qb/cmake/qbCompiler.cmake:488 (-fno-sanitize-recover=all), :480-482 (profiling-incompatibility warning) -->

See [Testing](../7_reference/testing.md) for the full reference, including running a single test by name.

**Checklist**

- [ ] Full suite green on the target platform and compiler.
- [ ] Suite green under the `sanitize` preset (ASan + UBSan).
- [ ] Suite green under `sanitize-thread` if the service is genuinely multi-core (multiple `VirtualCore` workers).
- [ ] If you enabled LTO or a portable baseline, the suite was run against *that* build configuration.

## 8. What to monitor

qb does not bundle a metrics exporter; instrument these signals from your application code and runtime.

| Signal | Where it comes from | Why it matters |
|---|---|---|
| Engine init failure | `qb::Main::hasError()` after `start()`; `LOG_CRIT` + a stderr line are emitted | A core failed to initialize — the process is up but not serving. Check on startup. |
| Per-core CPU | OS metrics per worker thread | At `setLatency(0)` each active core pins a CPU; a sudden drop or unexpected pin indicates a misconfiguration. |
| Disconnect reasons | Your protocol/session disconnect path; reason `-2` is "message too large" | A spike in `-2` disconnects means traffic is exceeding `max_message_size` — legitimate growth or an attack. |
| TLS handshake outcomes | `get_negotiated_tls_version()` / `get_negotiated_cipher_suite()` at handshake completion; OpenSSL error strings via `get_last_ssl_error_string()` | Failed handshakes and weak negotiated parameters surface cert/config drift early. |
| Connection count | Your accept path against `set_max_sessions()` (per handler; `QB_DEFAULT_MAX_SESSIONS` is `0`/unlimited) and OS fd limits | Approaching either limit means you are about to refuse connections. |
| Shutdown latency | Time from signal to `join()` return | A drain that exceeds the orchestrator grace period gets SIGKILLed; tune `setLatency`. |
| Log volume / level | The log file and roll behavior | `DEBUG`/`VERBOSE` left on in production inflates I/O and obscures real `WARN`/`CRIT` events. |

<!-- src: qb/src/qb/core/Main.cpp:926-928 (QB_LOG_CRIT/stderr on init failure), :932-935 (hasError), qb/src/qb/io/async/io.h:3153-3159,6436-6442 (disconnect reason -2), qb/src/qb/io/tcp/ssl/socket.h:1112,1158,1132 (introspection + get_last_ssl_error_string), qb/src/qb/io/async/io_handler.h:930 (set_max_sessions), qb/src/qb/io/system/ev_config.h:82 (MAX_CONNECTIONS hint) -->

**Checklist**

- [ ] Startup health gate: fail deploy if `hasError()` is true after `start()`.
- [ ] Per-core CPU and per-thread scheduling visible in your dashboards.
- [ ] Disconnect-reason and TLS-handshake metrics exported from application code.
- [ ] Alert on log `WARN`/`CRIT` rate.

## Pitfalls

- **Shipping a native binary.** A binary built with `QB_ENABLE_NATIVE_ARCH=ON` on a newer CPU can crash with an illegal instruction elsewhere. The option is `OFF` by default and every preset but `release-native` / `benchmarks` keeps it off, so this bites only when it was turned on deliberately — verify before you distribute. (§1)
- **`set_insecure()` reaching production.** It disables TLS peer verification and removes MITM protection. Grep for it before release. (§3)
- **Assuming `QB_WITH_SSL` is on.** If OpenSSL is absent at configure time, SSL is silently forced off and the transports compile out. Confirm `QB_WITH_SSL=1` in the actual build. (§3)
- **Relying on the default message limit.** Set an explicit limit per protocol. (§4)
- **Assuming a non-terminal signal shuts the engine down.** `start()` already registers `SIGINT` *and* `SIGTERM`, and only those two kill actors. Routing `SIGHUP`/`SIGUSR1` through `registerSignal()` delivers a `qb::SignalEvent` but stops nothing until you override `on(qb::SignalEvent &)`. (§6)
- **Testing only the default build.** A portable, LTO, or sanitizer build can expose latent bugs the default build hides. Run the suite against the configuration you ship. (§7)

## See also

- [Building from source](../7_reference/building.md) — every CMake option, in full.
- [CMake and dependencies](../7_reference/cmake_dependencies.md) — how OpenSSL, zlib, and the bundled deps are resolved.
- [Performance tuning](./performance_tuning.md) — sizing cores, affinity, and latency.
- [Resource management](./resource_management.md) — actor lifetimes and RAII patterns.
- [Error handling and resilience](./error_handling.md) — failure modes and recovery.
- [Testing](../7_reference/testing.md) — the test and CTest reference.
- [qb-io invariants](../7_reference/io_invariants.md) and [Core invariants](../7_reference/core_invariants.md) — the rules the runtime relies on.
