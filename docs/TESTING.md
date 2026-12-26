# Testing the qb framework

This guide covers how qb / qbm tests and benchmarks are organized, how to run the lane you
want, and how to add a new test. It is the authority for this repository and is self-contained
for a standalone `qb` checkout — the tier names, the label scheme and the `qb_add_test` contract
described here are the ones CI enforces.

## Tiers

Every test belongs to exactly one **tier** — a directory under `<module>/tests/` and a
`tier:<name>` CTest label.

| tier | directory | binds to | daemon? | parallel-safe |
|---|---|---|---|---|
| **unit** | `unit/` | pure logic — codecs, parsers, traits, a coroutine scheduler driven with no socket | no | yes |
| **system** | `system/` | in-process event loop + kernel objects: fds, signals, a loopback `127.0.0.1` client+server, a local TLS/QUIC handshake, a `qb::Main` engine | no (in-process) | mostly (ephemeral ports) |
| **integration** | `integration/` | an **external daemon** (`postgres:5432`, `redis:6379`) — **qbm-pgsql / qbm-redis only** | **yes** | no (shared daemon) |
| **benchmark** | `benchmark/` | google-benchmark harness; daemon-free unless explicitly `live` | usually no | run alone |
| **shared** | `shared/` | header-only test support (fixtures, mocks, corpora) — no `TEST()` | — | — |

> `integration/` means "an external daemon must be running" — nothing else. A loopback
> client+server is **system**, not integration. This is what keeps a daemon-free CI lane green.

## Labels & how to run a lane

Targets carry `tier:<t>` + `module:<m>` automatically, plus feature tags (`ssl`, `quic`,
`http3`, `ws`, `compression`, `coroutine`, `network`, `live`, `slow`, `serial`, …).

```sh
# Fastest inner loop: pure-logic, every module, in parallel.
ctest -L 'tier:unit' --parallel "$(nproc)"

# The universal daemon-free gate (CI without postgres/redis). ALWAYS green offline.
ctest -LE 'live'

# One module, all tiers / just its unit lane.
ctest -L 'module:qbm-http'
ctest -L 'module:qbm-redis' -L 'tier:unit'

# Integration lane (needs the daemons up; auto-serialized via RESOURCE_LOCK).
ctest -L 'tier:integration'

# Exclude TLS/crypto on a QB_HAS_SSL=OFF build; exclude signal/serial from a parallel run.
ctest -LE 'ssl'
ctest -LE 'serial' --parallel "$(nproc)"
```

`-L` AND-combines repeated flags (regex per flag); `-LE` excludes. `tier:unit` and `-LE live`
are the two load-bearing lanes.

## Daemon policy: missing daemon SKIPS, never FAILS

A `REQUIRES live` test follows one skip-not-fail rule. Most derive from the module's shared
fixture, which holds it (`qbm/redis/tests/shared/redis_integration_fixture.h`,
`qbm/pgsql/tests/shared/pg_integration_fixture.hpp`); a suite built on `::testing::Test` or a
static-exit binary applies the same rule, through the fixture's macro or written out in its own
`SetUp`. The endpoint is env-overridable (`REDIS_URI`, `QB_PG_DSN`); if the daemon is unreachable
the `SetUp` `GTEST_SKIP`s with the sentinel `QBM_INTEGRATION_SKIP_DAEMON_UNREACHABLE` and the
client's own error. Every case of the
binary skips: no case ran, qb's `main()` exits `QB_TEST_NO_CASE_RAN_EXIT_CODE` (75), the entry's
`SKIP_RETURN_CODE`, and the run reports **Skipped, not Failed** -- by the exit code. Never `throw` /
`ASSERT` on a missing daemon. The sentinel decides no verdict: `REQUIRES live` sets no
`SKIP_REGULAR_EXPRESSION` (since 3.4: the expression outranked the exit code, and a case that
FAILED beside one that printed the sentinel read Skipped). A binary some of whose cases run without
the daemon reads Passed, or Failed, on them. Print the sentinel only where the binary's daemon is
unreachable -- never streamed into an assertion, never for a second connection after the
fixture's connected (a failure with its own message), never for a condition of one case that is
not the daemon (a plain `GTEST_SKIP`).
"Unreachable" is the PROCESS's: once a connection of the binary reached a DSN, a later fixture
that cannot is a FAILURE with the client's error (the daemon went away mid-binary, or it refuses
this connection), never the sentinel -- each fixture keeps a process-wide record of the
endpoints a connection reached (`pg_reached_dsns()`, `redis_reached_uris()`), which its macro
reads (`QB_PG_DAEMON_UNREACHABLE`, `QB_REDIS_CONNECT_OR_SKIP`) -- and a Redis that answers but whose
FLUSHALL keeps failing (`-BUSY`, `-MISCONF`, `-LOADING`, `NOAUTH`) is reachable: a failure too.
A PostgreSQL that answers is a failure as well, with one exception the pgsql fixture names: a
build that cannot answer the authentication the server asks for (`pg_build_cannot_answer()`, a
build without OpenSSL) skips with the sentinel.
`FAIL()` returns from the base fixture's `SetUp` alone, so a derived `SetUp` that calls it returns
on `IsSkipped() || HasFatalFailure()` -- never on `IsSkipped()` alone, which goes on with a client
that is not connected and adds a second, misleading failure; a `TearDown` that issues a statement
skips it on the same condition. A Redis a whole budget was spent on -- one that answered and kept
refusing FLUSHALL, whether or not this process had reached it, or one this process reached and that
went away -- fails every later fixture at once with that budget's words: one budget per binary,
never one per case left, which would overrun the tier's timeout.
Each module's own lane (`tests.yml` in `qbm-pgsql` and in `qbm-redis`) holds executed equal to
registered and fails on any ctest `Skipped`, so a sentinel that hides a failure turns it red all
the same -- saying "the daemon was unreachable", which is why the sentinel must mean exactly that.

## Adding a test

Tests are registered through **one** helper (in `qb/cmake/qbFunctions.cmake`) — never a raw
`add_executable` + `add_test`.

Core libraries (`qb-core`, `qb-io`):

```cmake
qb_add_test(
    MODULE   qb-io
    TIER     unit                 # unit | system | benchmark
    NAME     uri-parse            # → target qb-io-test-unit-uri-parse
    SOURCES  unit/net/uri-parse.cpp
    LABELS   coroutine            # extra feature tags (tier:/module: auto-added)
    # REQUIRES ssl|quic|compression|network|live   TIMEOUT <s>   RESOURCE_LOCK <name>
    # WINDOWS_EXCLUDE   (POSIX-only test: skipped, not built, on Windows)
)
```

qbm modules (`http`, `pgsql`, `redis`):

```cmake
qb_register_module_test(
    MODULE_NAME redis
    TIER        integration
    TEST_NAME   string-commands   # → target qbm-redis-test-integration-string-commands
    SOURCES     integration/commands/string-commands.cpp
    REQUIRES    live              # → live label + integration RESOURCE_LOCK + skip-guard
)

qb_register_module_benchmark(
    MODULE_NAME redis
    BENCH_NAME  resp-parse        # → target qbm-redis-bench-resp-parse
    SOURCES     benchmark/resp-parse.cpp
)
```

The helper injects `tier:`/`module:` labels, a label per `REQUIRES` token, the per-tier default
`TIMEOUT` (unit 60 / system 120 / integration 300 s), the IDE `FOLDER`, and the `-Werror`
toggle. `REQUIRES ssl|quic|compression` compile-gates on the matching `QB_HAS_*` feature
(absent → the target is silently not registered, never a build error).

It links qb's `main()` (`qb-test-main`) and gives the entry its verdict rules: a binary of which
no case ran exits 75, the entry's `SKIP_RETURN_CODE` -- Skipped --; and GoogleTest's own summary
of a run of which no case passed, `[  PASSED  ] 0 tests.`, is APPENDED to the entry's
`FAIL_REGULAR_EXPRESSION`. A test that defines its own `main()` returns
`qb::test::no_case_ran_or(RUN_ALL_TESTS())`: returned as it is, `RUN_ALL_TESTS()` exits 0 when
every case skipped, and the entry reads Failed on that line, never Passed. The expression decides
toward Failed only, and after the skip code: a binary that exits 75 under the same line reads
Skipped. It matches ANY line the entry prints, its own as well as GoogleTest's: a test that passes
and prints that line reads Failed. `WILL_FAIL` would turn a match into Passed; `qb_add_test` sets
it on no entry.

A filter or a shard set in the ENVIRONMENT of a `ctest` run reaches every binary the run starts:
`GTEST_FILTER`, Bazel's `TESTBRIDGE_TEST_ONLY`, `GTEST_TOTAL_SHARDS` above 1 with
`GTEST_SHARD_INDEX`. A binary in which it selects no case exits 0 under GoogleTest's `0 tests`
summary, so its entry reads Failed; one in which it selects some runs only those. Run `ctest` with
none of them set: select entries with `ctest -R` / `-L`, and cases by running a binary yourself
with `--gtest_filter`.

### Naming

- Files: `<subject>-<aspect>.cpp` under the tier dir (drop the legacy `test-`/`bm-` prefix).
- Targets: `<module>-test-<tier>-<name>` / `<module>-bench-<name>`.

## Warnings as errors

```cmake
option(QB_TESTS_WERROR "Treat warnings as errors in test/benchmark targets" ${QB_CI})
```

Default **ON in CI** (`CI` env set), **OFF** for casual local builds. The per-phase "0-warning"
gate is verified with `-DQB_TESTS_WERROR=ON`. The option is the tests' and the benchmarks'. For the library's own
units, every CI lane configures with CMake's `-DCMAKE_COMPILE_WARNING_AS_ERROR=ON`, and a user's build does not.

## Standalone vs monorepo

Module **source tests** need a root that adds a qb source tree before adding the module:
its CMake code calls development helpers (`qb_status_message`, `qb_register_module`,
`qb_add_test`) that an installed qb package does not provide. Use the qb-dev root, or the
[module CI superbuild](https://github.com/isndev/qbm-http/blob/main/.github/ci/superbuild/CMakeLists.txt)
with `-DQBM_CI_QB_DIR=/path/to/qb` and `-DQBM_CI_MODULE_DIR=/path/to/qbm-http`.
The module's own CI uses that shape. Consuming an **installed** module is different:
`find_package(qbm-http CONFIG REQUIRED)` gives the `qbm::http` target; it does not build
the module's source tests.

## Quality bar (enforced during review)

- No wall-clock as an ordering oracle — use a bounded `pump_until(pred, deadline)` that fails
  loudly on timeout, not `sleep_for` + a `bool`.
- Ephemeral ports (`bind :0`), never fixed.
- Assert framework-observable truth, not a value the test itself set; no `x || !x`, no bare
  `SUCCEED()`/empty bodies, no `try/catch{}` that swallows a real failure.
- A coroutine/async test asserts its completion flag *after* the loop drains (no pass-if-never-run).
- Codec tests assert against external golden vectors, not `encode→decode` self-agreement.
- Throughput belongs in `benchmark/`, never in a ctest `EXPECT_LT(duration, …)` band.
