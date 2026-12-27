# Testing the framework

> **Audience:** Contributor · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported)

How the qb test suite is organized, how to build and run it with CTest and GoogleTest, and how the coverage option is wired.

**Prerequisites:** [Building qb](./building.md), [CMake options](./cmake_options.md) — **See also:** [CMake and dependencies](./cmake_dependencies.md), [FAQ](./faq.md)

## Summary

qb ships its unit and integration tests as GoogleTest executables, registered with CTest by the `qb_add_test` CMake helper. Tests are built only when `QB_BUILD_TESTS` is `ON` (the repo-root build forces it on). GoogleTest is resolved system-first, with a pinned from-source fallback through FetchContent. Every test registered by `qb_add_test` runs from `${CMAKE_BINARY_DIR}/bin/tests`, carries `tier:<tier>` and `module:<module>` CTest labels, and has a per-tier timeout (unit 60 s, system 120 s, integration 300 s, raised to 600 s for `requires-multicore` unless an explicit `TIMEOUT` overrides it). An optional `QB_BUILD_COVERAGE` flag adds lcov/gcovr report targets on Debug, non-Windows builds.

This page is for contributors building and running the suite, and for anyone adding a new test. It does not document the actor or I/O APIs the tests exercise — see the relevant reference pages for those.

## How the suite is organized

Test sources live under `tests/`, beside the `src/` include root rather than inside it, one subtree per library. The two are laid out as follows.

| Path | Contents |
| --- | --- |
| `qb/tests/core/unit/` | Focused unit tests, grouped by subject (`container/`, `core/`, `json/`, `lockfree/`, `patterns/`, `system/`, `type/`): one class or function in isolation. |
| `qb/tests/core/system/` | End-to-end actor-runtime tests, grouped by concern (`actor/`, `engine/`, `event/`, `messaging/`, `lifecycle/`, `coroutine/`, `concurrency/`, …): a real `qb::Main` across one or more cores. |
| `qb/tests/io/unit/` | qb-io unit tests, grouped by subject (`core/`, `coroutine/`, `crypto/`, `compression/`, `protocol/`, `ssl/`, `stream/`, …). |
| `qb/tests/io/system/` | qb-io integration tests, grouped by transport/feature (`tcp/`, `udp/`, `tls/`, `quic/`, `async/`, `session/`, …). |
| `qb/tests/{core,io}/benchmark/` | Performance benchmarks, built under `QB_BUILD_BENCHMARKS` (not `QB_BUILD_TESTS`). |
| `qb/tests/{core,io}/shared/` | Shared fixtures and helpers — not tests themselves. |

<!-- src: qb/tests/core, qb/tests/io -->

The distinction between unit and system is one of scope, not of mechanism — both are GoogleTest executables and both register through the same `qb_add_test` helper.

- **Unit tests** isolate one class or function with minimal dependencies. Examples: `unit/system/time.cpp` exercises `qb::duration` / `qb::mono_time` / `qb::wall_time`; `unit/container/string.cpp` exercises the string utilities; `unit/system/event-router.cpp` exercises event routing.
- **System/integration tests** verify several components working together. A typical core system test instantiates `qb::Main`, adds actors to one or more `VirtualCore`s, runs the engine, and asserts on the collected results and on `Main::hasError()`.

Both libraries use the same three tiers — `unit/`, `system/`, and `benchmark/` — each split into topic subdirectories. Coroutine coverage is a subject group inside `unit/` and `system/` (tagged with the `coroutine` label), not a separate tier.

### Naming and target conventions

Test sources sit in a topic subdirectory of their tier and are named for the subject under test — `actor/actor-add.cpp`, `core/uri-parse.cpp`, `system/time.cpp` — with no `test-` prefix. Each is registered with one `qb_add_test` call naming the module, tier, and short subject:

```cmake
qb_add_test(MODULE qb-core TIER system NAME actor-add SOURCES actor/actor-add.cpp DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-io   TIER unit   NAME uri-parse SOURCES core/uri-parse.cpp  DEPENDS ${PROJECT_NAME})
```

The helper derives both the executable and the CTest entry name uniformly as `<module>-test-<tier>-<name>`:

| Source | `qb_add_test` arguments | Target / CTest name |
| --- | --- | --- |
| `tests/core/system/actor/actor-add.cpp` | `MODULE qb-core TIER system NAME actor-add` | `qb-core-test-system-actor-add` |
| `tests/core/unit/system/time.cpp` | `MODULE qb-core TIER unit NAME time` | `qb-core-test-unit-time` |
| `tests/io/unit/core/uri-parse.cpp` | `MODULE qb-io TIER unit NAME uri-parse` | `qb-io-test-unit-uri-parse` |
| `tests/io/system/coroutine/channel-lifetime.cpp` | `MODULE qb-io TIER system NAME channel-lifetime` | `qb-io-test-system-channel-lifetime` |

<!-- src: qb/cmake/qbFunctions.cmake:575-582, qb/tests/io/unit/CMakeLists.txt:27 -->

Every test also carries CTest labels — `tier:<tier>` and `module:<module>`, plus any capability tokens from `REQUIRES` (`ssl`, `quic`, `compression`, `network`, `live`) — and a per-tier default timeout (unit 60 s, system 120 s, integration 300 s, raised to 600 s for `requires-multicore` unless an explicit `TIMEOUT` overrides it). To add a test, drop the source into the right tier/topic directory and add one `qb_add_test` line; there are no per-directory naming rules to remember.

## Building the tests

Tests compile as part of the standard build when `QB_BUILD_TESTS` is `ON`. The option defaults to `ON` (`qb/cmake/qbConfig.cmake:98`, with the default computed at `qb/cmake/qbConfig.cmake:87-97`), and the repository root forces it on for the development build (`qb-dev/CMakeLists.txt:38`).

```bash
# From the repository root
cmake -DCMAKE_BUILD_TYPE=Debug -DQB_BUILD_TESTS=ON -B build
cmake --build build --parallel
```

<!-- src: qb/readme/7_reference/building.md -->

When `QB_BUILD_TESTS` is `OFF`, `qb_add_test` returns early before defining any target, so no test executables and no CTest registrations exist (`qb/cmake/qbFunctions.cmake:584-587`).

Test executables are written to `${CMAKE_BINARY_DIR}/bin/tests` (`qb/cmake/qbFunctions.cmake:655-656`), not alongside the per-module build trees — under a multi-config generator (Visual Studio, Ninja Multi-Config) to `bin/tests/<CONFIG>`, which is where the Windows runtime DLLs are deployed (`qb/cmake/qbFunctions.cmake:552-561`; before 3.3 they landed in `bin/`, one directory away from their DLLs). After a build, list them with:

```bash
ls build/bin/tests/
```

### How GoogleTest is resolved

`qb_add_test` links each test against GoogleTest and `qb-test-main` (`qb/cmake/qbFunctions.cmake:624-630`), in place of `GTest::gtest_main`: its `main()` is GoogleTest's, with an exit code of its own for a binary of which no case ran (see [Pitfalls](#pitfalls)) — test sources do not declare their own. GoogleTest itself is resolved once, before any test target is defined, by `qb/cmake/qbFetchGoogleDeps.cmake`, only when `QB_BUILD_TESTS` (or `QB_BUILD_BENCHMARKS`) is on. The policy is:

- **`QB_USE_SYSTEM_GTEST=ON`** (default `OFF`) — require a system package via `find_package(GTest CONFIG REQUIRED)`; never fetch.
- **`QB_DEPS_FETCH_FALLBACK=ON`** (the default) — use a system GoogleTest if `find_package` locates one, otherwise build the pinned tag from source through FetchContent ("system if present, else git"). The from-source path needs network access on the first configure. The system copy is not a candidate under `QB_SANITIZE`, nor in a Debug build with `cl` or `clang-cl`, whose GoogleTest must be compiled at [qb's iterator level](./building.md#microsofts-iterator-checks).
- **`QB_DEPS_FETCH_FALLBACK=OFF`** — always build the pinned tag from source, ignoring any system copy.

The pinned tag is `QB_GOOGLETEST_GIT_TAG`, default `v1.15.2` (`qb/cmake/qbConfig.cmake:116`, marked advanced at `qb/cmake/qbConfig.cmake:120-121`). FetchContent is configured with `BUILD_GMOCK=ON` and `INSTALL_GTEST=OFF`. See [CMake and dependencies](./cmake_dependencies.md) for the full dependency-resolution model.

### Test resources

If OpenSSL is available (`QB_HAS_SSL`), `qb_setup_test_resources` registers a `qb_copy_test_ssl_resources` target that copies the committed SSL fixture directory into `build/bin/tests/ssl` (`qb/cmake/qbFunctions.cmake:1340-1414`). The flat `bin/tests/cert.pem` + `key.pem` pair that the tests actually load has exactly **one** producer, chosen at configure time: `generate_ssl_certs`, which writes a freshly generated self-signed `CN=localhost` pair, on any host where the configure has an `openssl` command -- `OPENSSL_EXECUTABLE` when set (neither `NOTFOUND` nor qb's own earlier choice), else the first that makes a certificate of the found OpenSSL's own, the default search's and PATH's (`_qb_openssl_command()`, `qb/cmake/qbOpenSSL.cmake`, Huly QB-1175); the committed pair only when that target does not exist. Two targets used to write those two names into that one directory, which made the certificate the suite tested a property of the build graph. Whichever target owns them now DECLARES them, with `BYPRODUCTS`, so they are nodes in the build graph rather than bytes some command happened to write: `ninja -t clean` removes them (it used to leave all four staged files behind, so a certificate from an earlier configuration survived a clean and could satisfy a later run), and a reintroduced second writer is a generate-time "multiple rules generate" error instead of a race. Because tests look up resources relative to their working directory, they must be launched from `bin/tests` — CTest sets that working directory automatically (`qb/cmake/qbFunctions.cmake:655-656,747-749`).

### Conditional suites

Some qb-io suites exist only when their optional dependency is present:

- **Crypto tests** (the `unit/crypto/` group — `crypto-primitives`, `crypto-jwt`, `kdf-and-tokens`, `asymmetric-keys`, … — registered with `REQUIRES ssl`) build only under `QB_HAS_SSL` (OpenSSL).
- **Compression tests** (`unit/compression/compression-codec`, registered with `REQUIRES compression`) build only under `QB_HAS_COMPRESSION` (zlib); `compression-zstd` / `compression-brotli` (`REQUIRES compression zstd` / `brotli`, 3.3) only with the opt-in codec, all three on the shared `codec_contract.h`.

<!-- src: qb/tests/io/unit/CMakeLists.txt:90-159,171,312-313 -->

Without the corresponding library these suites are not configured at all — they do not appear as skipped, they do not exist. QUIC has two registration shapes: `quic-endpoint-loop` requires `quic ssl network` and is absent without QUIC, while `quic-handshake` requires only `network` (`qb/tests/io/system/CMakeLists.txt:316-323`). The latter runs its negative availability cases when `QB_HAS_QUIC` is absent (`qb/tests/io/system/quic/quic-handshake.cpp:105-117`). Some multi-core core tests require more than one hardware thread; their cases skip on a single-core host (`qb/tests/core/system/engine/main-lifecycle.cpp:175-178`). The cases of `quic-handshake` and `quic-native-alloc-failure` that drive the native backend through its test hooks (`QB_IO_QUIC_TEST_HOOKS`: a peer's write-half reset, failing CSPRNG fills and connection writes, the ALPN NOACK, what a peer received or holds queued) run in every build with QUIC and the tests, whatever `QB_INSTALL` says -- `quic-native-alloc-failure` but under clang's `thread`, `memory`, `dataflow` or `leak` alone, off Apple: their runtime defines the allocation functions that suite replaces, and it is not registered there. Those two suites link a variant of qb-io built with the hooks — the same sources, dependencies and definitions plus the macro, in no install or export set, under no alias — instead of qb-io, which holds no hook in any tree, so every other suite tests the qb-io that ships (`qb/src/qb/io/CMakeLists.txt:182-198`). A test target that links both, or qb-io defining the macro, stops the configure (`qb/cmake/qbCompiler.cmake:1011-1074`).

### Build contracts

`qb/tests/io/unit/build-contracts/` holds the fixtures of qb-io's build contracts -- tests of how qb is built rather
than of what it does: scripts CTest runs with `cmake -P`, fixture projects configured apart, witnesses linked into a
program, a decoy include tree. Most of their CTest entries run CMake rather than a test executable, in the CTest
directory of their CMakeLists.txt rather than `bin/tests`, with timeouts of their own. One kind holds a compile-time
refusal (Huly QB-1248): `qb_add_build_contract()` (`qb/cmake/qbBuildContract.cmake`) registers an entry
`<module>-test-unit-<name>` that runs `cmake --build` of the same tree for its own target `<module>-contract-<name>`,
which is out of `ALL`, and passes when that build fails with one error, the `static_assert`'s message
(`qb/cmake/check_build_contract.cmake`, the nested build under `LANGUAGE=C` so that GCC's diagnostics are read in
English) -- a unit that compiles, or one refused for another reason too, fails it.
qb-io's are `qb-io-test-unit-inactivity-timer-not-a-base` and `-itself`;
qbm-http registers its own. The target of the entry's name is the contract's control -- the same unit with the refused
shape replaced by a sound one, built with the suite, compiled without coverage instrumentation and never run --,
written outside `bin/tests`; the function lists it in the global property `QB_BUILD_CONTRACT_TARGETS`, which the
coverage targets build, never in `QB_TEST_TARGETS`, the list of test executables. Such an entry compiles whatever the
contract's unit depends on that is out of date, so run it where the compiler works (a developer prompt on Windows with
Ninja). The verdict has an entry of its own, `qb-io-test-unit-build-contract-verdict`
(`qb/tests/io/unit/build-contracts/contract-verdict/check.cmake`): it compiles nothing, judges outputs planted in a
languageless fixture, holds each case to its own output and to the verdict's reason, and fails when the verdict
refuses the one expected error -- in GCC's form, coloured or not, MSVC's, beside a note and a source excerpt, ending
with a backslash -- or accepts a unit that builds, a second error, another reason (the message only in a note or a
source excerpt, beside another error), a failure that printed no error line, a warning, or an output in a language
it does not read: a verdict that accepted what it must refuse would turn every contract green, which no contract
could tell. It builds the fixture with Ninja or GNU make -- MSBuild adds `error MSB8066` and NMake `fatal error U1077`
to a custom command that fails -- under another generator with a Ninja found on the `PATH`, and is skipped, saying
so, when none runs. The verdict's `--config` is held by a multi-config fixture (Ninja Multi-Config: under a Ninja
generator the tree's own Ninja, otherwise one found on the `PATH`); when there is none, or it does not run, or it is
older than 1.10, the entry's last line says the configuration was not held.

A tree configured with `QB_SANITIZE` under g++ or clang has one entry more for each rule its sanitizers report:
`qb-core-test-unit-sanitizer-report-address`, `-undefined`, `-vptr`, `-thread`, `-leak`, `-init-order` and
`-strict-init-order` (Huly QB-1284). Each starts a program that breaks the rule, in the environment `ctest` was given,
and passes when the report ended that program. The last three are skipped where the runtime is not told to look
(`ASAN_OPTIONS=detect_leaks=1:check_initialization_order=1:strict_init_order=1`) or cannot. A failure there says that a
report does not end a program in this run, so that the other entries of the tree say nothing.

### The layout oracle of the build-mode macros

`qb-core-test-unit-abi-layout-modes` (Huly QB-1284) holds qb's rule that no build-mode macro changes a layout as a
compiled fact. It compiles one translation unit of every header of `qb/src/qb` -- the five umbrellas first; not the
event loop's C headers nor the vendored libraries' headers, which qb's own reach all the same; not the headers of a
capability the build lacks -- with `qb-core`'s own flags, in seven modes, each a build (`-DNDEBUG -O2`: CMake's
Release and RelWithDebInfo; `-O0`: Debug; `-DNDEBUG -Os`: MinSizeRel; `-D_DEBUG`, `-DDEBUG` and both at `-O0`; `-O2`
without `NDEBUG`: GCC and Clang define `__OPTIMIZE__`, `__OPTIMIZE_SIZE__` and `__NO_INLINE__` from a consumer's
`-O`, its build type, and the control expects in each mode what the compiler predefines there -- a `-fno-inline` in
the flags leaves `__NO_INLINE__` said not testable, never a false failure), with clang's dump of every record's layout and
canonical member types, and a second compile that probes, through `decltype` and by its type's spelling, every member of a record of every mode whose type may be an
enumeration -- a const or volatile one, one a typedef names, an unnamed one, one inside `std::atomic` -- for its
underlying type, its signedness included (`qb/scripts/check-abi-layout-modes.py`); a probe is trusted only for the
record it names -- none goes through a spelling that names several records (a local class named as a structure, a
class or a union of the global namespace), one whose second compile adds a layout under a key of the first named a
stand-in its own spelling declared and is dropped, and a member printed `enum ...` counts its probe only when that
enumeration's probe is held in every mode; a namesake enumeration of the global namespace is not told apart. A
template's body has no layout until a record made from it is laid out:
`qb/tests/core/unit/build-contracts/abi-layout/instantiations.h`, included after the headers, lays out the bodies qb's
headers do not, with stub arguments -- a class template, a partial specialization by arguments that select it, a member
template, a member class by its own explicit instantiation, a local class of a templated function by a call of its
function --, and the census reads the compiler's AST of the same
compile (`-ast-dump`: the declarations of `qb` in six modes, the whole unit in the release mode): every body of qb's
headers that becomes a record only by
instantiation, defined in its class or out of it, what it declares in each mode and the complete records made from it
-- a body is its place with its qualified name, one node however often clang prints it, never a place alone (a name
a macro pastes has none of its own, two bodies one macro writes share one). A local class of templated code is a body
-- of a member function defined out of its class template too, of a variable template's initializer, one body in a
lambda, a generic one's included -- (`not-laid-out.txt` lists, with its reason, the one no record can be made from;
an entry excuses the body it was written for, held by the digest of that body's lines: edited or replaced, the entry
fails). Every class template and alias template with a default template argument is listed in `default-arguments.txt`
with its use, the template with every default left out: the run writes each use, lays it out where it names a class
(its own record compared -- not a record the default shapes behind a pointer, a container or a member template, nor
an enumeration the use names), and fails where what it names -- the specialization, by its mangled name -- differs (a
line may end with facts of the floors key, `ssl=ON`, and is judged where they hold, and with the word `incomplete`
where its use is incomplete in every mode); a variable template's default is refused, a function template's
is not held (a function has no layout here). The census is total over the release
mode's dump, every line of which it holds to the dump's grammar (a type printed on several lines is joined to its
node): every record definition of qb's headers is a body judged, a body that holds no storage, a record made from a
body, a closure's class or a record placed by the name clang gives its layout, or the entry fails, saying what it
looked for; the run says how many closures the headers define and how many the unit lays out. A
body that declares a data member, a base, a virtual function or an alignment in some mode and of which no record is
made in every mode it is defined in fails the entry, by its place, saying what to add; one that declares none of them
in any mode needs no layout; the records compared and the bodies laid out are held to floors that are MEASURES
(`build-contracts/abi-layout/floors.txt`, one row a configuration -- the standard, SSL, compression, logging, the
jthread and the `expected` qb uses --, printed by `scripts/abi-layout-floors.py`; the row is the one the compiler and
its library name; a configuration with no row is not checked, said among the entry's first lines and in its last --
`ctest -V` shows them, a plain `ctest` nothing of a passing entry --, unless qb's option `QB_ABI_LAYOUT_REQUIRE_FLOORS`
is ON, as the cmake workflow's four clang rows set it; its `abi-layout-floors` job holds the file to the command's output
on Linux, its rows and no other), so that one body leaving the census
fails it;
and every specialization keyed by
a stub of the header that has a virtual function must be instantiated whole there. Apple clang's AST dumper crash
(21 on qbm-http's headers) is the one skip: its layouts are compared as ever, and a clean compare ends skipped,
naming the compiler; LLVM clang 22 or later runs the census. Any other compiler's dying AST compile fails the entry,
and so does a dump that cannot be written, saying no room. qb's workflow holds the oracle's nine entries (the
compare and the self-test's eight shards) executed and not skipped on its clang rows.
Every record present in every mode whose layout differs fails it, whoever owns it -- a key that names several records
(a local class's name, a closure's place) differs when two modes each hold a layout the other holds fewer of; so does a
record of `qb`, `nanolog`, `ska` or `uuids` -- qb's call owns the vendored namespaces -- that exists in some modes only,
a template specialization too, whether a mode selects it or only those modes instantiate it (an `assert`: instantiate
in every mode, outside the conditional, each record the finding names -- `static_assert(sizeof(T) != 0)`, the object
`sizeof(T{})` for a closure a member initializer declares -- to clear it); and so does a member that may be an
enumeration and that no probe reaches -- one whose name C++ cannot spell at namespace scope: declare it out of the
function or the class template, an alias left in place, as qb's own are. A
record of another namespace that some modes only instantiate, and the copies some modes hold more of under a key of
several records, are counted and listed. Before the headers, a planted fixture -- for each macro a member, a base, a
virtual function, an alignment, an alias and an enumeration whose width the next member absorbs (held by a member, a
const and a volatile member, an enumeration a typedef names, an unnamed one), two more enumerations, templates, records
of one mode, two specializations a static selects, records of another namespace held, not held and instantiated, local
classes and a lambda, an enumeration through `std::atomic`; an alias and an enumeration
selected through a constant derived from `NDEBUG`; a member under `_DEBUG` and `DEBUG` together -- must come out named
exactly, or the entry fails. It fails too under its floor of records
compared or of bodies laid out, when a mode does not compile and when an exclusion excludes nothing;
`qb-core-test-unit-abi-layout-modes-refusals-1-of-8` to `-8-of-8` run those refusals on planted headers (the script's
`--self-test`, dealt to eight entries: the case that compiles qb's headers alone in the last, the others in turn,
every shard checking the whole deal). Several Apple architectures are compared one run
each. `qb-io-test-unit-debug-macro-consumer` holds the `DEBUG` mode's compile of the headers under every compiler, the
oracle's own skip included, and `qb-core-test-unit-debug-macro-sources` every unit of every library target defined
under `src/qb` -- found at the end of the configure, the loop, qb-io and qb-core today --, checked for syntax with its
own target's flags and the compiler of the directory where its language is enabled (`-Zs` for MSVC's and clang-cl's,
`-fsyntax-only` otherwise; no debug-information option for the Microsoft kind, and every compile in a working directory
of its own), `DEBUG=1` defined and every `-DNDEBUG` taken off, after a control that the macro reaches
the unit (`qb_add_debug_macro_build_test()`; `qb-core-test-unit-debug-macro-scope` holds the scoping under every
compiler, on a fixture, with the derivation's shapes -- objects through an ALIAS, a generated unit, a shared library's
export symbol, an IMPORTED library's objects, a compiler behind a launcher -- and a compiler that refuses any
definition of `NDEBUG`, each configure given the build's compilers with their argument, toolchain file, sysroot,
platform and toolset). Under a compiler that is
not clang or that
targets the Microsoft ABI, or without Python 3.9, both oracle entries are registered and skip, saying why.
`qb_add_abi_layout_test()` (`qb/cmake/qbAbiLayout.cmake`) registers them, and a qbm module calls it for its own headers
with its own target and qb's namespaces (`NAMESPACES qb nanolog ska uuids`), and its own `INSTANTIATIONS` and
`BODY_FLOOR`. What the oracle does not see -- a vtable, which is NOT compared (clang lays one out only for code
generation, none under `-fsyntax-only`), a width a template's argument selects in a specialization that is not laid out,
an enumeration held only through a pointer or a heap container, an enumerator's value -- is listed in the
script's docstring; `qb/scripts/check-abi-macro-split.py` reads the text of qb's own headers for the vtable: it refuses
every line a conditional on a build-mode macro of its list, or on a macro derived from one, compiles -- a virtual
function added under one among them -- and every line that names `qb::debug`, unless a reason is pinned; a value
returned, a pragma, an include, a `#line` or `__COUNTER__` under such a conditional is refused with no reason possible,
and a header whose text it cannot read as a compiler would is refused whole; not the vendored headers, nor a width
another constant derived from them selects, which it does not follow.

### Running under sanitizers

To build and run the suite instrumented, configure with a sanitizer preset rather than a plain Debug build: `cmake --preset sanitize` for AddressSanitizer + UndefinedBehaviorSanitizer, or `cmake --preset sanitize-thread` for ThreadSanitizer. The `QB_SANITIZE` flag (default empty) applies its sanitizer list to every qb, qbm, and test target plus the link step, regardless of `CMAKE_BUILD_TYPE`. The GitHub Actions `sanitize` and `sanitize-thread` workflows run these presets on Ubuntu with Clang; `sanitize` keeps LeakSanitizer on (`ASAN_OPTIONS=detect_leaks=1`, Linux's default), so a test that leaks fails there, and so does a forked child that leaks and calls `exit()` (3.4, Huly QB-1246: the lane ran with it off until then). It then runs qb-core's tests a second time with `QB_TEST_UNPOOLED_FRAMES=1`, which gives every coroutine frame back to the allocator as it dies: a use of a dead frame is then reported, where the frame pool hides it (Huly QB-1325). Do the same with `QB_TEST_UNPOOLED_FRAMES=1 ctest --preset sanitize -L module:qb-core`. A sanitized configure never takes a system GoogleTest: the framework is built from the pinned tag so that it is instrumented like the code under test — a non-instrumented one produces `container-overflow` false positives at the library boundary (`qbFetchGoogleDeps.cmake:65-73`). See `QB_SANITIZE` in [CMake options](./cmake_options.md).

## Running the tests

`enable_testing()` is invoked once at the repository root (`qb-dev/CMakeLists.txt:172`), not inside qb, so CTest discovers the whole tree. There are two ways to run tests.

### With CTest

CTest is the recommended driver for CI and for the full suite. Run it from the build directory:

```bash
cd build

# Run every discovered test
ctest

# Run in parallel across N jobs
ctest -j8

# Verbose output (per-case results and any stdout from failing tests)
ctest -V

# Run only tests whose name matches a regular expression
ctest -R messaging          # the messaging suites (messaging-api, …)

# Select by label
ctest -L coroutine          # every test tagged 'coroutine'
ctest -L tier:unit          # every unit-tier test
ctest -L module:qb-io       # every qb-io test
```

Every test registered by `qb_add_test` carries `tier:<tier>` and `module:<module>` labels (plus any capability tags such as `ssl` or `coroutine`) and a per-tier timeout (unit 60 s, system 120 s, integration 300 s, raised to 600 s for `requires-multicore` unless an explicit `TIMEOUT` overrides it), and runs with its working directory set to `bin/tests` (`qb/cmake/qbFunctions.cmake:747-749` for the working directory, `:753-764` for the labels, timeout, resource locks, `RUN_SERIAL`, the no-case-ran code and the no-case-passed line). The `-R` regular expression matches the CTest test name (which equals the target name from the table above); `-L` matches labels. Two labels also decide how ctest schedules the test, derived from the label so no call site can forget them: `requires-multicore` adds the shared `qb-multicore` `RESOURCE_LOCK`, so two engines that pin their cores to the same CPUs never run at once (`qb/cmake/qbFunctions.cmake:507-509`), and `serial` sets `RUN_SERIAL`, so a test that measures WHEN a parked core wakes or how much CPU it burns runs with nothing beside it (`qb/cmake/qbFunctions.cmake:523-526`, applied at `:762-764`).

### Running an executable directly

Running a test binary directly exposes GoogleTest's own command-line flags. Launch it from `bin/tests` so it can find its resources:

```bash
cd build/bin/tests

# Run one suite, colorized
./qb-core-test-system-actor-add --gtest_color=yes

# Run a single test case within that executable
./qb-core-test-system-actor-add --gtest_filter='*SpecificCase*'

# List the cases an executable contains
./qb-core-test-system-actor-add --gtest_list_tests
```

See the GoogleTest documentation for the full flag set.

## Writing a test

Test cases use the standard GoogleTest macros. A unit test includes `<gtest/gtest.h>` and the headers under test, then declares `TEST(Suite, Case)` or, with a fixture, `TEST_F(Fixture, Case)`. No `main()` is needed — `qb-test-main` supplies GoogleTest's (see [Pitfalls](#pitfalls)).

```cpp
// A focused unit test.
#include <gtest/gtest.h>
#include <qb/system/time.h>

TEST(Duration, DefaultAndExplicit) {
    qb::duration d{};
    EXPECT_EQ(d.count(), 0);
    // ... the same case then checks an explicitly-constructed duration.
}
```

<!-- src: qb/tests/core/unit/system/time.cpp:64-72 -->

A system test drives the actor runtime. The common pattern is `start()` then `join()`: `Main::start(bool async = true)` defaults to `async = true` (`qb/src/qb/core/Main.h:1034`), spawning worker threads and returning after the startup barrier succeeds (or failed workers finish teardown), after which `join()` blocks until every core has stopped (`qb/src/qb/core/Main.h:1059`). Passing `start(false)` instead turns the calling thread into a worker; call `join()` afterward if other cores may still run. The calling thread blocks inline until its core stops, and `start(false)` puts its affinity back when it returns (`qb/src/qb/core/Main.h:1034`, `qb/src/qb/core/Main.cpp:900-912`). Either way, collect results into an `std::atomic` (or a response event) and assert after the run completes, including on `Main::hasError()`.

```cpp
// A minimal actor system test.
#include <gtest/gtest.h>
#include <atomic>
#include <qb/main.h>
#include <qb/actor.h>

namespace {
std::atomic<int> g_seen{0};

struct Ping : qb::Event {};

class Worker : public qb::Actor {
public:
    qb::io::async::task<bool> onInit() final {
        registerEvent<Ping>(*this);
        push<Ping>(id());   // send to self
        co_return true;
    }
    void on(const Ping &) {
        ++g_seen;
        kill();             // work done; stop this actor
    }
};
} // namespace

TEST(WorkerSuite, HandlesPing) {
    g_seen = 0;

    qb::Main engine;
    engine.addActor<Worker>(0);   // core 0; equivalent to core(0).addActor<Worker>()

    engine.start();               // spawn worker threads (async, the default)
    engine.join();                // block until all actors stop

    EXPECT_FALSE(engine.hasError());
    EXPECT_EQ(g_seen.load(), 1);
}
```

<!-- src: qb/tests/core/system/event/service-event-ring.cpp:171-174 -->

`Main::addActor<A>(core_id, args...)` is a convenience equivalent to `core(core_id).addActor<A>(args...)`; both return an `ActorId` (`qb/src/qb/core/Main.h:259,1080`). For staged work inside a test — sequencing steps or waiting on a condition — schedule continuations with `qb::io::async::callback` from within the actors rather than sleeping in the test thread.

### Registering the test with CMake

Add one `qb_add_test` call to the `CMakeLists.txt` of the tier you are adding to. Name the module, tier, short subject, and the source path (relative to the tier directory); follow the surrounding lines in that file:

```cmake
qb_add_test(MODULE qb-core TIER unit NAME my-feature SOURCES core/my-feature.cpp DEPENDS ${PROJECT_NAME})
```

That registers the target and CTest entry as `qb-core-test-unit-my-feature`. Optional dependencies gate through `REQUIRES` (for example `REQUIRES ssl` builds the case only under `QB_HAS_SSL`); extra CTest labels go through `LABELS`.

<!-- src: qb/tests/core/unit/CMakeLists.txt:25-38 -->

`qb_add_test` links GoogleTest and `qb-test-main` for you; do not list `gtest_main` under `DEPENDS` (the helper strips that name: from archives the linker takes the first `main()` it meets, and which one ran the cases would hang on the link order — `qb-test-main` comes before the dependencies today). Reconfigure CMake after editing the file, then rebuild.

## Coverage

`QB_BUILD_COVERAGE` (default `OFF`, `qb/cmake/qbConfig.cmake:156`) enables coverage instrumentation. It applies only when **all** of these hold: `CMAKE_BUILD_TYPE` is `Debug`, the platform is **not** Windows, qb is the top-level project, `lcov` plus `gcov` are found on the system, and `QB_COVERAGE_KIND` is `gcov` (`qb/CMakeLists.txt:163-209`). When any condition fails, the build proceeds without coverage and emits a warning if the tools are missing. That last condition is the one a clang host trips: `qbCompiler.cmake` gives clang `-fprofile-instr-generate -fcoverage-mapping`, which writes `.profraw` and never a `.gcno`, so lcov and gcovr would run the entire suite and then report nothing. The four target names are still created there, as stubs that fail immediately and name the alternatives — a GCC toolchain, or the superproject's LLVM-native `coverage` target.

When enabled — **and only when qb is the top-level project** (`qb/CMakeLists.txt:160`); an embedded qb
contributes instrumentation and leaves the report to the superproject — four targets are registered.
`qb-coverage-run` runs `ctest` once; the three report targets read the counters it produced and are
ordered after it, so any subset of them in one `cmake --build` runs the suite once and reports the same
numbers:

| Target | Tool | Output |
| --- | --- | --- |
| `qb-coverage-run` | lcov | zeroes the counters, runs the suite (no report) |
| `qb-coverage` | lcov | lcov `.info` report |
| `qb-coverage-xml` | gcovr | Cobertura XML |
| `qb-coverage-html` | gcovr | HTML report |

<!-- src: qb/CMakeLists.txt:278-304, qb/cmake/CodeCoverage.cmake -->

The exclusion list filters out system headers, benchmarks, modules, the vendored forks, examples, and the test sources themselves so the report reflects framework code (`qb/CMakeLists.txt:215-233`). A typical run:

```bash
cmake -DCMAKE_BUILD_TYPE=Debug -DQB_BUILD_COVERAGE=ON -B build
cmake --build build --parallel
cmake --build build --target qb-coverage-html
```

The instrumentation flags (`-g -fprofile-arcs -ftest-coverage`, plus `--coverage` on GCC) are GCC/gcov-oriented; the targets `FATAL_ERROR` at configure time if their tool is absent.

## Pitfalls

- **No tests in a tests-off build.** With `QB_BUILD_TESTS=OFF`, `qb_add_test` returns before creating anything — there are no executables and nothing for CTest to discover. The repo-root build forces the option on, so this only bites custom configurations.
- **Run from the right directory.** Tests resolve resources (SSL certs, fixtures) relative to `bin/tests`. CTest sets this automatically; if you launch a binary by hand, `cd build/bin/tests` first or resource-dependent cases fail.
- **Check the requirements of each suite.** A missing dependency can exclude a test target entirely. In particular, suites that require QUIC are absent without libngtcp2. `quic-handshake` requires only `network` and still runs its two availability cases without QUIC. Check enabled features before drawing conclusions from a passing run.
- **An entry of which no case ran reads Skipped, never Passed.** Every binary `qb_add_test` builds — qb's own, and a module's through `qb_register_module_test` — takes its `main()` from `qb-test-main`, an archive: when no case ran and none failed — every case it was asked to run skipped itself, or, asked for every case (no filter, no shard: how CTest runs an entry), it had none to run, none registered or every one `DISABLED_` — it exits with `QB_TEST_NO_CASE_RAN_EXIT_CODE` (75, written once in `qb/cmake/qbTestMain.cmake`), which every entry sets as its `SKIP_RETURN_CODE`, and CTest reports the entry Skipped by name. A process that fails after its cases (a static destructor, a sanitizer's report at exit, a crash) exits otherwise and stays Failed; a filter or a shard that holds no case, `--gtest_list_tests` and `--help` exit 0. A test that defines its own `main()` keeps it, and returns `qb::test::no_case_ran_or(RUN_ALL_TESTS())` itself (`qb/tests/shared/qb_test_no_case_ran.h`). One expression decides a verdict from what an entry prints, toward Failed only: every entry `qb_add_test` registers — qb's, a module's, a consumer's — appends GoogleTest's own summary of a run of which no case passed, `[  PASSED  ] 0 tests.`, to its `FAIL_REGULAR_EXPRESSION` (`QB_TEST_NO_CASE_PASSED_EXPRESSION`, `qb/cmake/qbTestMain.cmake`). It matches any line the entry prints, its own as well as GoogleTest's — a test that passes and prints that line reads Failed — and `WILL_FAIL` would turn a match into Passed; `qb_add_test` sets it on no entry. An own `main()` that returns `RUN_ALL_TESTS()` as it is exits 0 when every case skipped, under that line: its entry reads Failed, the expression named on its line, never Passed. Through `no_case_ran_or()` the binary exits 75 under the same line, and CTest reads the skip code before any expression: Skipped. A filter that matches no case prints the line too, exit 0 — an entry registered with one would read Failed; `qb_add_test` registers none. A filter or a shard taken from the environment does the same to every binary of a `ctest` run: with `GTEST_FILTER`, Bazel's `TESTBRIDGE_TEST_ONLY`, or `GTEST_TOTAL_SHARDS` above 1 set around it, a binary in which the filter matches no case, or whose shard is empty, exits 0 under that line and its entry reads Failed, and one in which it selects some cases runs only those — run `ctest` with none of them set, select entries with `ctest -R` / `-L`, and cases by running a binary yourself with `--gtest_filter`. `qb-io-test-unit-no-case-ran` holds every one of those exits, and the verdicts under the CTest that configured the tree. Otherwise an entry is Skipped when no case of it ran, Failed when one failed, Passed otherwise. `REQUIRES live` sets no skip expression (since 3.4, Huly QB-1284; CTest's `SKIP_REGULAR_EXPRESSION` outranks the exit code, and the daemon's phrase made a binary whose cases ran read Skipped, a failure among them too): a live binary whose daemon is unreachable skips every case and reads Skipped by the code, and one some of whose cases run without the daemon reads Passed, or Failed, on them. `qb-io-test-unit-live-registration` and the same contract hold the three under CTest. A threadsafe death test's child runs its case again through the same `main()`: a child that skips before its statement exits 75, which `EXPECT_DEATH` takes for a death — a death test whose child may skip names the message its statement prints, never an empty one.
- **A test that counts allocations, or makes one fail, replaces all twenty allocation functions or none.** A sanitizer's runtime defines every global `operator new` and `operator delete`, and a form a binary leaves out stays the runtime's: a block one family takes and the other gives back is an alloc-dealloc mismatch under AddressSanitizer — GoogleTest's `stable_sort()` takes its buffer with the nothrow `new` and gives it back with the sized `delete`, in every binary. Include `qb_test_global_allocation.h` (`qb/tests/shared/`, on the include path of every test `qb_add_test` builds, through `qb-test-main`) in ONE unit of the binary and define `qb::test::global_allocation::admit(std::size_t) noexcept` there: it sees the size of every allocation first, and refuses one by returning false — `std::bad_alloc` out of a throwing form, `nullptr` out of a nothrow one. A test that weighs what an object holds, rather than what it asks for, defines `QB_TEST_GLOBAL_ALLOCATION_LIVE` before that include and reads `qb::test::global_allocation::live()`: the octets of every block the program holds, each at its usable size, whichever thread made it (Huly QB-1280). Where the runtime defines the forms strong — clang's Thread-, Memory- and DataFlowSanitizer and its LeakSanitizer alone, off Apple — a binary that defines any of them does not link: there the header defines none and `qb::test::global_allocation::replaced` is false, so a case that needs the replacement skips, and a binary every case of which needs it is not registered (`uri-alloc`'s gate in `qb/tests/io/unit/CMakeLists.txt`). `qb-io-test-unit-global-allocation` holds the header to its twenty forms.
- **Coverage is narrow.** `QB_BUILD_COVERAGE` works only on Debug, non-Windows, with lcov + gcov present, and the GCC/gcov toolchain. It is not a general-purpose option across all build types.
- **Coroutine tests must clean up the per-thread state.** Async coroutine fixtures call `qb::io::async::init()` in `SetUp` and reset state in `TearDown`. The minimum is `qb::io::async::listener::current.clear()` (`qb/tests/io/system/async/callback-dispatch.cpp:58-65`, whose `reset_async_context()` is an intent-named alias of `qb::io::async::init()`); fixtures that spawn coroutines drain the scheduler first — `run_for(5ms)` then `reset_coro_scheduler()` then `clear()` — to avoid leaking suspended coroutine frames across tests (`qb/tests/io/unit/coroutine/scope-structured-concurrency.cpp:58-63`). Follow the existing fixture pattern in the file you are adding to.
- **CI coverage is split across workflows.** The cross-platform CMake workflow builds Release. Dedicated Ubuntu workflows run ASan/UBSan, TSan, coverage, and format checks across all tracked sources in scope. Clang-tidy is intentionally script-driven through `scripts/clang-tidy.sh` rather than a CMake workflow. Linux jobs ask apt for libngtcp2 and its OpenSSL crypto helper (`libngtcp2-crypto-ossl-dev`, which needs OpenSSL 3.5 or newer); the Ubuntu 24.04 image they run on has no such helper, the install does not pull the GnuTLS one (qb has no GnuTLS backend), and QUIC stays auto-disabled there (`QB_WITH_QUIC=AUTO`): those rows build no QUIC, and of the QUIC binaries run `quic-handshake` alone, for its two cases of a build without QUIC. qb-io's QUIC cases run where QUIC is built: on the macOS row of the `cmake` workflow -- under `select` and `poll` too, for the QUIC members of the per-backend matrix -- and, on Linux, in the `quic-static-vcpkg` workflow alone, linked against pinned static archives (the macOS branch of the `cmake` workflow's configure step and the head of `quic-static-vcpkg.yml` say so, and `qb/tests/io/system/CMakeLists.txt:636-638`). No workflow of this repository runs on Windows.

## See also

- [Testing your actors](../6_guides/testing_actors.md) — the kit qb ships for testing YOUR actor code (`<qb/testkit.h>`): this page is about qb's own suite.
- [Building qb](./building.md) — configure presets, build types, toolchains.
- [CMake options](./cmake_options.md) — every `QB_*` flag, including `QB_BUILD_TESTS`, `QB_BUILD_COVERAGE`, `QB_USE_SYSTEM_GTEST`, and `QB_SANITIZE`.
- [CMake and dependencies](./cmake_dependencies.md) — how GoogleTest and the other dependencies are resolved.
- [Glossary](./glossary.md) — definitions of system test, unit test, regression test, and the tier/module CTest labels.
