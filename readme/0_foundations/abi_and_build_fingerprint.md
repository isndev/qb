# ABI, the cache line, and the build fingerprint

> **Audience:** Contributor · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported) — 0cd84ee2

qb ships as public headers plus a compiled archive, and several of those headers change the *layout* of public types according to macros the **consumer** sets. This page is the machinery that turns that class of silent corruption into a link error you can read — plus the cache-line constant everything is laid out on, and the rest of `qb/utility/`.

**Prerequisites:** none — **See also:** [Foundations overview](./README.md) · [The pipe](./buffers.md) · [Containers](./containers.md) · [Building qb](../7_reference/building.md)

## The problem this exists to solve

Two translation units can each be internally consistent, link cleanly, run — and disagree about the size of a type they both name.

That is not a hypothetical. `KNOWN_L1_CACHE_LINE_SIZE` is a documented public knob, and on a host whose real `hw.cachelinesize` is 128 it is the honest value to set. Measured for 3.0 against an installed prefix on arm64, three things changed together:

| | as shipped | `-DKNOWN_L1_CACHE_LINE_SIZE=128` |
|---|---|---|
| `QB_LOCKFREE_CACHELINE_BYTES` | 64 | 128 |
| `sizeof(qb::Event)` | 64, align 64 | 128, align 128 |
| `CoroutineFrameAllocator::kAlign` | 64 | 128 |

A consumer compiled with the knob against an archive compiled without it therefore disagrees with the archive about which pool bucket a coroutine frame belongs to, and about how wide an event is. Nothing catches that: not the compiler (each translation unit is internally consistent), not the linker (vague-linkage bodies merge silently and the winner is decided by link order). The program compiles, links, runs, and corrupts memory. The recorded symptom is `AddressSanitizer: heap-buffer-overflow WRITE of size 200`, exit 134, with zero diagnostics before that point (`qb/src/qb/utility/abi.h:20-30`).

## The mechanism: the symbol's *name* is the configuration

The archive **defines** one symbol per axis, named after the value it was compiled with. Every consumer translation unit that parses a qb header **references** one symbol per axis, named after the value *it* is being compiled with:

```cpp
QB_ABI_USED QB_ABI_RETAIN inline const void *const abi_fingerprint_actor64[] = {
    &QB_ABI_SYM_VERSION, &QB_ABI_SYM_CACHELINE, &QB_ABI_SYM_EXCEPTIONS,
    &QB_ABI_SYM_CORO_DEBUG, &QB_ABI_SYM_STD_JTHREAD, &QB_ABI_SYM_ACTOR_ID
};
```
<!-- src: qb/src/qb/utility/abi.h:391-393 -->

Where fingerprint references are retained, equal configuration resolves them and a different configuration fails to link, naming the axis and *this* translation unit's value. The transcript below reproduces this by compiling one object at 128 and the other at 64; it was taken for 3.0 and predates the actor64 array name:

```
Undefined symbols for architecture arm64:
  "_qb_abi_cacheline_128", referenced from:
      qb::detail::abi_fingerprint in main.o
```

The current retained array is `abi_fingerprint_actor64`; its name still includes `abi_fingerprint` so the linker's `referenced from:` line leads to `qb/utility/abi.h` and its explanation.

The archive's side of the story is one command away, and needs no demangler:

```sh
nm -g <prefix>/lib/libqb-io.a | grep qb_abi        # -> _qb_abi_cacheline_64
strings <prefix>/lib/libqb-io.a | grep '^qb-abi '  # -> qb-abi qb=<version> cacheline=64 exceptions=1 …
```
<!-- src: qb/src/qb/utility/abi.h:47-50 -->

These are the commands the 3.0 archive was read with. The current source spells its fingerprint as `qb-abi qb=<version> cacheline=64 exceptions=1 coroutine_debug=0 std_jthread=1 actor_id=64` for those axis values; inspect the built archive to read its actual values (`qb/src/qb/utility/abi.h:264-266`). The definitions live in `qb/src/qb/io/abi.cpp:45-51`.

**There is no opt-out macro, deliberately.** Every axis below is a configuration in which the two sides are provably unsound together; the fix is to rebuild qb with the same setting, not to silence the check (`qb/src/qb/utility/abi.h:58-60`).

Two implementation details are load-bearing rather than decorative, and both were measured rather than assumed:

- **`__attribute__((used))`** is what makes the check per-translation-unit rather than per-optimiser-whim. Without it, a constant-initialised, never-read pointer array is discarded at `-O1` and above, and a lone oddly-configured translation unit slips through (`qb/src/qb/utility/abi.h:285-288`).
- **`__attribute__((retain))` is not optional on ELF.** `used` only stops the *compiler* from dropping the array; GNU ld's `--gc-sections` discards the unreferenced section before it resolves the relocations inside it, so every mismatched configuration linked cleanly under `-ffunction-sections -fdata-sections -Wl,--gc-sections` — with clang-19 *and* g++-14, ld 2.44. That is a common consumer setting, so without `retain` the check would be silently defeated for exactly the builds most likely to use it (`qb/src/qb/utility/abi.h:277-284`). It is applied on ELF only (3.4, Huly QB-1271): GCC ignores `retain` anywhere else with a warning, which failed every g++ build on macOS that treats warnings as errors. Off ELF, `used` is what was measured on Mach-O -- it implies no_dead_strip -- and clang treats `retain` as `used` on every non-ELF format; a GCC on ELF whose assembler predates binutils 2.36 still ignores `retain`, with the same warning.

On MSVC and clang-cl the same axes are additionally emitted as `#pragma detect_mismatch` records, which the Microsoft linker reports as `LNK2038` naming **both** values (`qb/src/qb/utility/abi.h:413-422`). That pragma is a verified no-op on Mach-O and ELF, so it is a bonus on Windows, never the mechanism. It goes through `_Pragma` rather than `#pragma` because a `#pragma` line's arguments are not macro-expanded — both sides of the comparison would otherwise read `QB_ABI_STR(...)` and could never differ (`qb/src/qb/utility/abi.h:406-412`).

## Fingerprint axes

An axis qualifies only if a difference between archive and consumer is (a) *possible* in a build that otherwise compiles and links, (b) *silent* — no diagnostic from any tool, and (c) *unsound* — it changes the layout of a public type, or the body of an entity the archive also defines (`qb/src/qb/utility/abi.h:63-68`).

| Axis | Symbol | What differs |
|---|---|---|
| qb version and identity layout | `qb_abi_version_M_m_p_actor64` | installed headers and archive are one unit, and nothing else detects skew. It is also the axis that catches a consumer compiled with **no** qb CMake usage requirements at all |
| cache line | `qb_abi_cacheline_N` | changes the event and coroutine-frame-pool layout |
| exceptions | `qb_abi_exceptions_[01]` | `-fno-exceptions` forks inline bodies the archive also defines |
| coroutine debug | `qb_abi_coroutine_debug_[01]` | `QB_DEBUG_COROUTINES` changes `task<T>::promise_type` |
| jthread source | `qb_abi_std_jthread_[01]` | Changing the jthread representation can move later members; measure the concrete build rather than reuse historical structure sizes |
| actor identity | `qb_abi_actor_id_64` | fixed by the source layout; widening identities changes the event header and requires a coherent rebuild |

<!-- src: qb/src/qb/utility/abi.h:73-83 -->

The arm64 measurement taken for 3.0 recorded `sizeof(qb::Event)` and frame-pool alignment 64 → 128, eight exception-dependent inline bodies (two also defined by the archive), and a coroutine promise 32 → 40. Its jthread probe recorded `qb::jthread` 16 → 24, `qb::Main` 88 → 96 and `qb::VirtualCore` 8648 → 8656. These are historical build measurements, not sizes or counts asserted for the current candidate. The occupied event header grew from 16 to 24 bytes in the arm64 ActorId64 comparison; that measurement is not a general wire or plugin compatibility guarantee.

Configurable axis values are derived **once**, in `abi.h`, from the raw knob — and qb's own switch is then defined *from* that value: `QB_LOCKFREE_CACHELINE_BYTES` is `QB_ABI_CACHELINE_BYTES` (`qb/src/qb/utility/prefix.h:66`), and `QB_COMPAT_HAS_STD_JTHREAD` is `QB_ABI_STD_JTHREAD` (`qb/src/qb/utility/compat.h:60`). The actor-identity token is fixed by the source layout, not a consumer knob. The configurable values cannot drift from the things they fingerprint, because there is only one derivation (`qb/src/qb/utility/abi.h:165-169`).

The version comes from qb's CMake usage requirements, never from a literal written in the header. A translation unit compiled without them — a hand-written `-I`/`-l` line — is not merely missing the version, it is also missing `QB_HAS_SSL` / `QB_HAS_QUIC` / `QB_HAS_COMPRESSION`, and gets a program whose inline feature answers contradict the archive's out-of-line ones. So that case gets a symbol whose *name* says what to do about it:

```
"_qb_abi_version_unknown__compile_with_qb_s_cmake_usage_requirements_actor64", referenced from:
```

This is the current symbol spelling selected when the CMake version definitions are absent (`qb/src/qb/utility/abi.h:249-255`).

### Actor identity changes require a coherent rebuild

The [approved 3.3 ActorId64 source exception](../../VERSIONING.md#approved-33-exception-complete-actor-identities) remains subject to performance validation. Rebuilding is required, but does not restore the removed 32-bit source syntax.

The 64-bit identity layout must not be combined with a 32-bit archive, even when both
builds carry the same release version. Where fingerprint references are retained,
`qb_abi_actor_id_64` and the version-symbol suffix `_actor64` reject either direction.
The retained array's distinct `abi_fingerprint_actor64` name prevents old and new consumer
translation units from coalescing away each other's layout references. Rebuild the complete
qb/module/consumer object graph with coherent headers and archives. Source:
`qb/utility/abi.h` and `qb/io/abi.cpp`.

The numeric codec uses `raw64()` and `ActorId::from_raw(std::uint64_t)`. The old
`uint32_t` constructor and numeric conversion are unavailable; a truncated identity cannot
recover its missing generation. An actor id applies within one engine run, not as a durable
or globally unique name. External storage and transport must define width, byte order and
format version themselves. These fingerprints do not migrate event bytes or persistent data,
validate general ABI compatibility, or certify separately linked plugins. The installed
`SameMajorVersion` package check also does not encode the approved source exceptions: a
successful version check does not prove an unmodified 32-bit consumer compiles.

### What is deliberately excluded

Each exclusion must be re-argued before it changes (`qb/src/qb/utility/abi.h:85-127`):

- **`NDEBUG`** — selects **no** layout of a record qb declares, nor do `_DEBUG`, `DEBUG` and the optimizer's level (`__OPTIMIZE__`, `__OPTIMIZE_SIZE__`, `__NO_INLINE__`, which a consumer's `-O` defines). Under MSVC `_DEBUG` alone also picks the debug layouts of the standard library (`_ITERATOR_DEBUG_LEVEL` 2), whose containers, and a qb record holding one, are laid out otherwise. qb is compiled with `_ITERATOR_DEBUG_LEVEL=0` in every build type, and asks it of the targets that link it, so the layouts are the same; that library's `#pragma detect_mismatch` makes the linker refuse a mix (`LNK2038`), except through a DLL, whose import library records no level, and `qb/utility/abi.h` refuses at compile time a source at another level ([what that asks of a program](../7_reference/building.md#microsofts-iterator-checks)). qb's part is kept by two guards, each for what it reads. The reader of the text, `qb/scripts/check-abi-macro-split.py`, reads qb's own headers: it refuses every line a conditional on a build-mode macro -- of its list, or any name under `_LIBCPP_`, `_GLIBCXX_` or `_MSVC_STL_` --, or on a macro derived from one, compiles -- a virtual function added under one among them --, every line that names `qb::debug` and every line whose `assert` argument writes (`++`, `--`, an assignment, read as its head says: it runs wherever NDEBUG is not defined), unless a reason is pinned; a value returned, a pragma, an include, a `#line` or `__COUNTER__` written on a line such a conditional governs (one a macro's replacement holds is answered as any line is), and a governed line whose macros reach a value CMake writes in a template, are refused with no reason possible, and a header is refused whole where its reading and a compiler's are known to part (its head lists those texts, and what it may misread without refusing); not the vendored headers, nor a width another constant derived from them selects, which it does not follow. The compiled fact, the ctest entry `qb-core-test-unit-abi-layout-modes`, compiles every header of `qb/src/qb` but the event loop's and the vendored libraries' in seven modes, each a build — `-DNDEBUG -O2` (CMake's Release and RelWithDebInfo), `-O0` (Debug), `-DNDEBUG -Os` (MinSizeRel), `-D_DEBUG`, `-DDEBUG` and both at `-O0`, `-O2` without `NDEBUG` — with clang, and compares every record's layout with canonical member types (an alias counts for the type it names), and the underlying type of every enumeration a member of a record holds — its type taken from the member, so a const member, an enumeration a typedef names and an unnamed one count alike —, after a planted control (`qb/scripts/check-abi-layout-modes.py`, 3.4, Huly QB-1303). Every record present in every mode whose layout differs fails it, whoever owns it: qb's, the vendored libraries' (`qb::uuid` is `uuids::uuid`; nanolog's `NanoLogLine` is built in the consumer by `QB_LOG_*`), the standard library's, a local class or a lambda's closure; so does a record of `qb`, `nanolog`, `ska` or `uuids` that some modes only declare — a template specialization too, whether a mode selects it or only those modes instantiate it (an `assert`: instantiate in every mode each record the finding names to clear it) —, and a member that may be an enumeration and that no probe reaches (one whose name C++ cannot spell at namespace scope: declare it out of the function or the class template, as qb's own are). Only counted, not compared: a record of another namespace that some modes only instantiate (the standard library's assert machinery), and more copies of a closure or a local class in some modes than in the others. A template's body has no layout until a record made from it is laid out: an instantiation header of the test lays out the bodies qb's headers do not, with stub arguments, and the test's census — the compiler's AST of the same compile, every body of qb's headers that becomes a record only by instantiation, whatever its namespace, the local classes of templated functions included — fails it when a body that can hold storage (a data member, a base, a virtual function, an alignment) is laid out in no mode it is defined in (each laid out but the ones listed with the reason none can be; one that holds none of them needs no layout; every record definition of qb's headers in the release mode's dump placed, or the entry fails naming it), and it fails when what a class or alias template's name denotes with its default template arguments left out -- every argument as the compiler resolved it -- is not the same in every mode (a variable template's default is refused, a function template's is not held). Neither guard holds a width a template's argument selects in a specialization no translation unit lays out. The compiled test does not see a vtable — clang lays one out only for code generation, none under `-fsyntax-only` —, a width a template's argument selects in a specialization that is not laid out, an enumeration held only through a pointer or a heap container, an enumerator's value, nor a closure or local class a mode picks between two places of a function: the script's docstring lists them. The reader of the text skips the vendored headers, which the compiled test alone reads. GCC and MSVC lanes skip it. Until 3.4 a consumer's `DEBUG` macro did not let qb's headers compile at all (it rewrote nanolog's `LogLevel::DEBUG`); that mode compiles now and is compared too, and such a consumer names the level `nanolog::log_level_debug`. A Debug consumer against a Release archive is a *supported, CI-tested* configuration, and an unset `CMAKE_BUILD_TYPE` — CMake's default — is one of the three the install-consume workflow builds. Putting `NDEBUG` in the fingerprint would turn the default consumer configuration into a hard link failure.

  There is a residual here and it is **open, not fixed**: a count taken for 3.0 found 39 `assert(` sites and 7 `#if*NDEBUG` blocks inside `inline` and template bodies in shipped headers, so two translation units that disagree about `NDEBUG` emit two bodies under one vague-linkage symbol and **object order alone** decides which survives. Measured with the same two objects on macOS/ld-prime and Linux/GNU ld 2.44: `main.o tu_dbg.o` exits 0, `tu_dbg.o main.o` exits 134. It stays open because every candidate fix costs more than it saves — the constraint a user can act on is written where a user will see it, under "Do not mix `NDEBUG` across translation units" in [Building qb](../7_reference/building.md).
- **`__cpp_rtti`** — `-fno-rtti` cannot compile qb at all (`Event.h` uses `typeid`). Already loud, at the first translation unit.
- **`-std=c++20` vs `-std=c++23`** — neither the language mode nor the `qb::expected` selector is fingerprinted. The C++20 requirement remains a minimum, not a promise that all public types have identical layouts. `qb::expected` is qb's variant-backed type when `std::expected` is unavailable and an alias of `std::expected` when the standard library provides it. Equal `sizeof` does not make these representations interchangeable. An out-of-line function must not pass `qb::expected` by value across translation units selecting different implementations, and weak inline parser bodies must not coalesce across those implementations. Redis's `extract_*` helpers construct it on the consumer side after a stable value/error exchange; the parser's result-using functions have mode-distinct template symbols. Its mixed-standard link test covers both directions and object orders.
- **`QB_HAS_SSL` / `QB_HAS_QUIC` / `QB_HAS_COMPRESSION` / `QB_WITH_LOGGING`** — they gate whole types, never a member of a type that exists in both configurations. A missing type usually fails compilation; a consumer using bare `-I`/`-l` can still compile with a mismatched QUIC flag, which the version fingerprint catches at link time rather than allowing silent corruption (`qb/src/qb/utility/abi.h:114-120`).
- **`QB_ENABLE_UDS`** — defined unconditionally by `qb/io/config.h`, so it cannot differ between two translation units.
- **Standard-library hardening / debug modes** (`_GLIBCXX_DEBUG`, `_LIBCPP_HARDENING_MODE`, …) — real ABI axes, but not qb's to arbitrate; the standard libraries carry their own ABI tags.
- **Architecture, pointer size, target triple** — the linker already refuses those.

## `QB_ABI_ANCHOR`: entities that must exist exactly once per process

A handful of qb entities are *identity* rather than data: the event type-id counter, the per-type static that caches an id drawn from it, the router's disposer table, the `ServiceActor` registry, the per-thread `listener` and `VirtualCore`, the coroutine frame pool, and the `no_protocol()` null-object sentinel — which is compared **by address**.

Every one of them is a vague-linkage entity: an `inline` variable, a static data member of a class template, or a function-local `static`. Vague linkage means "N definitions, the linker keeps one", and *which* linker does the keeping matters. The static linker folds them within one image; the dynamic linker coalesces the remaining weak definitions **across** images. That second step is what `-fvisibility=hidden` turns off (`qb/src/qb/utility/abi.h:307-317`).

The cross-image measurement taken for 3.0 recorded an exact, silent failure. Host executable plus a `dlopen`ed plugin, both statically linking qb, plugin compiled `-fvisibility=hidden` (`RTLD_LOCAL` and `RTLD_GLOBAL` alike):

```
 plugin default visibility (control)   plugin -fvisibility=hidden
 &_type_id_counter 0x100e18000 (both)  &_type_id_counter 0x1021b0000 / 0x10744c158
 host: KillEvent=1  SignalEvent=2      host:   KillEvent=1  SignalEvent=2
 plug: KillEvent=1  Noop=7             plug:   KillEvent=1  Noop=2   <-- COLLISION
```
<!-- src: qb/src/qb/utility/abi.h:321-329 -->

Two distinct event types hold id 2, so the router sends them to the same slot. Both runs exit 0 and print nothing. `visibility("default")` on the anchor restores the coalescing, measured on the same harness with the plugin still compiled `-fvisibility=hidden`.

The attribute has a **second** job that decides whether an anchor can be shared at all. A `thread_local` defined out of line in a `.cpp` emits a `non-external` TLS descriptor — private to its image by construction — so two images that each link `libqb-io.a` get two per-thread event loops on the *same* thread, and neither dyld nor the linker says a word. The same entity defined `inline` in a header emits a **weak-external** descriptor that dyld coalesces. That is why these anchors live in headers rather than in `.cpp` files, and why moving one back would silently reintroduce the split (`qb/src/qb/utility/abi.h:333-344`).

`QB_ABI_ANCHOR` is empty on MSVC: qb annotates no symbol for `__declspec(dllimport)` today, so a Windows *shared* build needs the export-macro work first. On ELF and Mach-O it is exactly the annotation `-fvisibility=hidden` requires (`qb/src/qb/utility/abi.h:347-360`).

## The cache line: `qb/utility/prefix.h`

```cpp
#define QB_LOCKFREE_CACHELINE_BYTES    QB_ABI_CACHELINE_BYTES        // 64 by default
#define QB_LOCKFREE_EVENT_BUCKET_BYTES QB_LOCKFREE_CACHELINE_BYTES

struct QB_LOCKFREE_CACHELINE_ALIGNMENT    CacheLine   { uint32_t __raw__[…]; };
struct QB_LOCKFREE_EVENT_BUCKET_ALIGNMENT EventBucket { uint32_t __raw__[…]; };
```
<!-- src: qb/src/qb/utility/prefix.h:66-68, :123-140 -->

`CacheLine` and `EventBucket` are padding structs sized to exactly one line, usable as a base class or a member to guarantee an object starts on a line boundary. The alignment macros behind them expand to `alignas(...)` under GCC/Clang and `__declspec(align(...))` under MSVC (`qb/src/qb/utility/prefix.h:72-73`, `:90-91`). Two more macros are set per architecture: `QB_LOCKFREE_PTR_COMPRESSION` where the platform has spare virtual-address bits, and `QB_LOCKFREE_DCAS_ALIGNMENT` for 128-bit CAS (`__x86_64__`, `__aarch64__`).

### How one constant reaches the event ceiling

`EventBucket` is the unit an event is measured in, and the mailbox ring's capacity is derived so a bucket count fits a 16-bit field. So the cache-line constant propagates all the way to a user-visible limit — measured here at both settings:

| | 64-byte line | 128-byte line |
|---|---|---|
| `sizeof(EventBucket)` | 64 | 128 |
| `SharedCoreCommunication::MaxRingEvents` = `uint16_t::max() / bucket` | **1023** | 511 |
| `VirtualCore::kMaxDeliverableBuckets` (widest event that can cross a core) | 1023 buckets | 511 buckets |
| that ceiling, in bytes | 65 472 | 65 408 |
| one standard event pipe segment | 256 KiB | 256 KiB |

An event wider than the ceiling can never be enqueued into a peer mailbox, because the ring enqueue is all-or-nothing. The flush does not retry it: it logs at `LOG_CRIT`, reports an `oversize` dead letter, disposes the event and skips it (`src/qb/core/VirtualCore.cpp:674-680`). That is the practical face of "keep events small" — the number is 1023 buckets, and it comes from here.

A new event pipe has no segment. Its first ordinary allocation takes a 256 KiB segment. A 128-byte bucket halves the number of buckets that fit in those bytes. See the [pipe memory profile](./buffers.md#memory-it-grows-and-it-does-not-come-back).

## The rest of `qb/utility/`

Four small headers round out the layer. None of them is a facility you go looking for; all four are things you will read in a stack trace or a compile error.

**`compat.h` — the C++20/23 seam.** `qb::jthread`, `qb::stop_source` and `qb::stop_token` alias the standard ones when the library advertises `__cpp_lib_jthread`, and fall back to qb's own implementations otherwise; `QB_COMPAT_FORCE_THREAD_FALLBACK` forces the fallback (`qb/src/qb/utility/compat.h:60-68`). `qb::expected` / `qb::unexpected` do the same against `<expected>` (`qb/src/qb/utility/compat.h:248-251`). The jthread selector is fingerprinted, including both ways of selecting its fallback; the expected selector is not. The header also carries `qb::byteswap` (used by [`qb::endian`](./encoding.md#byte-order)) and `qb::to_underlying` (`qb/src/qb/utility/compat.h:211-215`).

**`build_macros.h` — platform detection and the export macro.** Defines `__WIN__SYSTEM__` / `__LINUX__SYSTEM__`, sets `WIN32_LEAN_AND_MEAN` and `NOMINMAX` before any Windows header, and supplies `QB_API` / `QB_GET` — `__declspec(dllexport|dllimport)` under `QB_DYNAMIC` on Windows, empty elsewhere (`qb/src/qb/utility/build_macros.h:32-33`, `:61-74`). It is also where `QB__THROW` / `QB__NO_EXCEPTIONS` branch on `__cpp_exceptions`, the same macro the ABI exceptions axis reads, so the two cannot disagree.

**`branch_hints.h` — optimiser hints.** `qb::likely(expr)` and `qb::unlikely(expr)` wrap `__builtin_expect` and return the expression unchanged on compilers that lack it (`qb/src/qb/utility/branch_hints.h:40-63`). `QB_ASSUME(cond)` is the standard C++23 `[[assume]]` where available, falling back to `__builtin_assume` / `__assume` / a guarded `__builtin_unreachable()` (`qb/src/qb/utility/branch_hints.h:81-85`, `:86-100`). **`QB_ASSUME`'s expression must have no side effects** — unlike an `assert`, it is never evaluated at run time. `QB_NOINLINE` and `QB_COLD` keep the slow half of a hot path out of line; `QB_MSVC_FORCEINLINE` does the opposite for a small hot function that carries a cold branch — `inline` everywhere, `__forceinline` on MSVC, which does not shrink-wrap (a cold call puts its stack frame on every path) and stops inlining a function a cold branch made bigger. The task and generator promise destructors use it for their suspension-tracking hook; an `await_suspend` must not, since MSVC refuses to inline one into a coroutine (warning C4714) (`qb/src/qb/utility/branch_hints.h:141-151`). `QB_MSVC_NOINLINE` is for a rare read behind `[[unlikely]]` on a hot path -- a call on MSVC, plain `inline` on GCC and Clang. MSVC leaves a block of one or two instructions where the source has it, whatever the attribute says, and the hot path jumps over it; a call it lays out after the function's hot code. GCC and Clang move the block on the attribute alone and need no call. `detail::event_wire::buckets` reads the width of an event too wide for its header through it (`qb/src/qb/utility/branch_hints.h:130-151`, `qb/src/qb/core/Event.h:694-709`). What lives across that call takes a callee-saved register, which the function then saves at every call of its own: none more in the loop that receives the events, one in a local reply or forward, so their wide event is copied by a function of its own (`copy_wide_event`, `qb/src/qb/core/VirtualCore.cpp:1645-1652`). `QB_GNU_ALWAYS_INLINE` is the mirror image for GCC and Clang -- `[[gnu::always_inline]] inline` there, plain `inline` on MSVC -- for a small hot member a large unit's `inline-unit-growth` budget would otherwise drop: a channel's plain `send` / `recv` awaiters carry it on their `await_ready` / `await_resume`, which g++ 14 had stopped inlining in a unit that also instantiated the timed awaiters (+23 instructions a message, Huly QB-1225) (`qb/src/qb/utility/branch_hints.h:153-167`). `QB_ALWAYS_INLINE` (since 3.4) forces it on every compiler, `__forceinline` on MSVC and `QB_GNU_ALWAYS_INLINE` elsewhere, for a small hot member that no coroutine calls: the two halves of a session registry's broadcast carry it (`qb/src/qb/utility/branch_hints.h:169-182`). The header also holds `QB_NO_SANITIZE_VPTR`, which is no optimiser hint: clang's `no_sanitize("vptr", "cfi-derived-cast")`, and nothing on any other compiler. It marks the constructor of a CRTP base that names its derived object while that object is under construction and only hands the reference on -- `tcp::client`, `udp::client`, `udp::server`, `file` and a QUIC stream session attach the protocol their derived class declares, `base<>` registers its derived object as an event's handler -- and takes clang's `-fsanitize=vptr` and `-fsanitize=cfi-derived-cast` checks out of that one function: during the base's construction the object's vptr still names a base constructed before it (`qb::Actor`, for an actor that is a client), and clang 19 reported the cast for every polymorphic derived class. Every other check runs there as before, and every other function keeps its vptr checks (`qb/src/qb/utility/branch_hints.h:184-218`).

**`nocopy.h` — the non-copyable base.** `struct qb::nocopy` deletes both copy *and* both move members, so a class deriving from it is non-copyable **and** non-movable unless it re-enables what it needs (`qb/src/qb/utility/nocopy.h:59-77`). That second half surprises people: `qb::lockfree::spsc::ringbuffer` and `mpsc_unbounded_queue` derive from it, and so cannot be returned by value.

## Pitfalls

- **`KNOWN_L1_CACHE_LINE_SIZE` is a public ABI axis, not a tuning flag.** Setting it on the consumer and not on the library is a link error by design; setting it on both re-lays out `qb::Event`, halves the mailbox event ceiling *in buckets* (1023 → 511; in bytes it barely moves) and leaves the standard event pipe segment at 256 KiB. If you set it, set it for the whole build.
- **A hand-written `-I`/`-l` line will not link.** You get `qb_abi_version_unknown__compile_with_qb_s_cmake_usage_requirements_actor64`, which is the intended outcome: without qb's CMake usage requirements you are also missing the feature macros, and the resulting program's inline answers contradict the archive's (`qb/src/qb/utility/abi.h:249-255`).
- **Do not mix `NDEBUG` across translation units.** It is deliberately *not* in the fingerprint, so nothing will tell you; the residual is documented above and in [Building qb](../7_reference/building.md).
- **Do not move a `QB_ABI_ANCHOR` entity out of a header into a `.cpp`.** It silently changes a weak-external TLS descriptor into a private one, and two images then get two copies of something that must be one (`qb/src/qb/utility/abi.h:333-344`).
- **`-fvisibility=hidden` on a plugin needs the anchors.** Without them the event type-id counter is duplicated per image and two event types collide on one id — with no crash and no message (`qb/src/qb/utility/abi.h:321-329`).
- **`QB_ASSUME` is not `assert`.** Its expression is never evaluated; a side effect written inside one simply does not happen (`qb/src/qb/utility/branch_hints.h:73-76`).
- **`qb::nocopy` also deletes the move members** (`qb/src/qb/utility/nocopy.h:71-76`). If you inherit it and want moves, declare them.

## See also

- [Foundations overview](./README.md) — the rest of the layer below the event loop.
- [The pipe](./buffers.md) — `EventBucket`'s main consumer, and the cache-line assertion on `pipe<T>::swap`.
- [Containers](./containers.md) — the configure-time twin of this check, `QB_ABI_UNORDERED_MAP`.
- [Encoding and conversion](./encoding.md) — `qb::byteswap`, which lives in `compat.h`.
- [Building qb](../7_reference/building.md) · [CMake options](../7_reference/cmake_options.md) — the build knobs these axes read.
