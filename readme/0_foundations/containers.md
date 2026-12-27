# Containers

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported) — 0cd84ee2

The four container families qb adds to the standard library: the node-stable hash map and set the engine holds references into, their flat open-addressing counterparts, the case-insensitive wrappers HTTP headers and query strings use, and `qb::string<N>` — the inline fixed-capacity string that makes an event relocatable.

**Prerequisites:** none — **See also:** [Foundations overview](./README.md) · [The pipe](./buffers.md) · [Core invariants](../7_reference/core_invariants.md) · [Encoding and conversion](./encoding.md)

## Two hash maps, and the one property that separates them

```cpp
#include <qb/system/container/unordered_map.h>
#include <qb/system/container/unordered_set.h>

namespace qb {
template <class K, class V, class H = std::hash<K>, class E = std::equal_to<K>, class A = …>
using unordered_map      = ska::unordered_map<K, V, H, E, A>;       // node-based
template <class K, class V, …>
using unordered_flat_map = ska::flat_hash_map<K, V, H, E, A>;       // open addressing

template <class K, …> using unordered_set      = ska::unordered_set<K, H, E, A>;
template <class K, …> using unordered_flat_set = ska::flat_hash_set<K, H, E, A>;
}
```
<!-- src: qb/src/qb/system/container/unordered_map.h:70-71, :121-122 -->
<!-- src: qb/src/qb/system/container/unordered_set.h:53-54, :82-83 -->

Both are from the vendored `ska_hash` library and both are drop-in for their `std::` equivalents. The difference is where the value lives, and it is the only thing you need to decide between them.

| | `qb::unordered_map` / `unordered_set` | `qb::unordered_flat_map` / `unordered_flat_set` |
|---|---|---|
| Layout | chained buckets, value in an individually allocated entry | open addressing with robin-hood probing, value inline in the table |
| Rehash invalidates | iterators only | **iterators, references and pointers** |
| Locality | one indirection per lookup | none |
| Use when | you hold a reference, pointer or `&map[k]` across an insertion | you only ever look up and copy out |

`qb::unordered_map` gives the same stability contract `std::unordered_map` does: **a rehash invalidates iterators but not references or pointers to elements** (`qb/src/qb/system/container/unordered_map.h:74-81`). That guarantee matters when a caller retains an element across insertions; the engine's current registries are different examples. `CoreInitializer::_registered_services` is a membership set (`src/qb/core/Main.h:220`), and the actor-facing event router's `_registered_events` is an `internal::key_table` (`src/qb/system/event/router.h:1552`). Since 3.2, `VirtualCore::ActorMap` has been a dense vector of `std::unique_ptr<Actor>` in two banks. The ordinary bank uses the slot of the actor id. The service bank uses the service tag. Each bank is a `qb::allocator::region_vector`, whose storage from 64 KiB is a region the next engine rebuilds it in ([Buffers](./buffers.md#what-an-engine-leaves-to-the-next-one)) (`src/qb/core/VirtualCore.h:189`); the actor lives behind its `unique_ptr` when the slot moves, and the old node map cost a `malloc`/`free` and two hashed probes per actor lifetime.

Measured on this checkout: a reference taken from a `qb::unordered_map<std::string, int>` before 10 000 further insertions — many rehashes — still reads the right value afterwards.

### What that changes about the bugs you can write

This is worth being precise about, because "node-based" is often read as "safe", and it is safe against exactly one thing.

- **Reference use-after-free across a rehash: cannot happen.** The node is not moved.
- **Iterator invalidation across an insert: still happens.** Holding an iterator (or a range-`for`) across an insertion into the same map is undefined behaviour in both variants.
- **Reentrancy: still happens.** If a value's destructor, or a callback invoked while you hold a reference into the map, erases *that* entry, the node is freed and the reference dangles. Node stability protects you from the container reorganising itself; it protects you from nothing you do yourself.
- **Whenever a value's destructor runs, `size()` is what a walk of the map visits and what `find()` finds** (since 3.4, Huly QB-1284), and the value that dies is not among them. During `clear()`, the map's destructor and an assignment the node map still holds the entries not reached; the flat map holds none.
- **A value's destructor that reaches a node map finds it whole.** `erase()`, `clear()` and the map's destructor take the entry out -- counted out, unlinked -- before they destroy its value, as `std::unordered_map` does: the destructor does not find its own entry, and may erase another one, or insert during an erase -- the position that erase returns is then not valid. A range erase takes its whole range out before the first of its values dies, and their destructors may do the same there; `erase(begin(), end())` of a large map costs less than in 3.3.0. During `clear()`, the map's destructor or an assignment each entry leaves the map that way too, and a value's destructor may also insert, reserve, rehash, `clear()` again, swap, move or assign the map: an insertion, a reserve or a rehash made there parts the map from the entries still to die -- they die in that `clear()`, `find()` no longer sees them, `size()` counts what was put in since, and an iterator held to one of them is no longer valid, as after any rehash. It may end the map during `clear()` only, never during an assignment. What it inserts during the map's destructor or an assignment dies there too: a value whose destructor always puts its own key back never lets them finish.
- **A value's destructor may reach a flat map too**, under other terms: its values are in its slots. `clear()`, the map's destructor, an assignment and `erase(begin(), end())` take them all out before the first one dies: a destructor finds the map empty, and may insert -- what is inserted during `clear()` stays, during the map's destructor or an assignment it dies in a further turn --, reserve, `clear()` again, swap, move or assign the map, never end it. `erase()` moves the value out and lets it die last, the others still there; the position it returns is not valid when the destructor changed the map. The erase of a part of the map takes the whole part out before the first of its values dies: a destructor may search and walk the map there, and must not change it. A value whose move or whose destructor may throw dies in its slot in an erase: its destructor must not reach the map there. One whose move leaves its destructor something to do -- a type with a destructor and no move constructor is copied -- must not change the map there.
- **What an insertion is given may be in the map itself**, node or flat: `map.emplace(key, map.at(other))` reads the value before the map grows, not after (since 3.4 for the flat maps, Huly QB-1284). The references held elsewhere go with the growth of a flat map as before.

So when auditing engine-adjacent code that indexes a `qb::unordered_map`, the questions are "does anything insert while this iterator is live?" and "can this callback erase the entry I am holding?" — not "can this reference move?".

### The alias is unconditional, and must stay that way

`qb::unordered_map` resolves to `ska::unordered_map` in **every** build configuration. It must never be made to depend on `NDEBUG`, `CMAKE_BUILD_TYPE`, or any other build macro, and the header says so as a `@warning` rather than as a comment (`qb/src/qb/system/container/unordered_map.h:83-101`).

The reason is that this is a **public type used as a data member of public classes** — `qb::VirtualCore`, `qb::Main`, `qb::router::*`, and qbm's own headers. A macro-selected implementation would make `sizeof(qb::unordered_map<int,int>)` differ between two translation units (measured: 32 against 40), so a consumer compiled one way against a library compiled the other reads one map's storage through the other's layout. The observed symptom is a runtime abort far from the cause — `std::overflow_error: __next_prime overflow` — with no diagnostic from the compiler or the linker, because each translation unit is internally consistent and vague linkage merges the bodies silently.

The invariant has a configure-time guard: qb publishes the implementation as a token, `set(QB_ABI_UNORDERED_MAP "ska" CACHE INTERNAL ...)` (`qb/cmake/qbConfig.cmake:662`), each installed module records the token it was built against (its `qbm-<mod>Config.cmake` is generated from `qb/cmake/qbmModuleConfig.cmake.in`), and a mismatch fails at `find_package()` rather than at run time. That is the same family of protection as the [link-time ABI fingerprint](./abi_and_build_fingerprint.md), one layer up in the build system.

### The standard members the fork had wrong

Upstream `ska_hash` predates C++20 and is no longer maintained. qb's copy is a declared fork, and every local change carries a `qb local modification` comment in the source. Besides `contains()`, 3.3 brought five members to the standard's contract (Huly QB-369 to QB-373):

- **`try_emplace(k, args...)`** builds the mapped value from all of `args` (zero, one or several), and constructs nothing when `k` is present; its arguments are then not moved from. Upstream passed `k, args...` to the pair's constructor, so only the one-argument form compiled. The node map builds the element in place. The flat map builds a pair and moves it into its slot, because its robin-hood displacement moves elements anyway.
- **`merge(src)`** (lvalue and rvalue) takes every element whose key is absent and leaves the others in `src`. Upstream copied everything and left `src` whole. On the node set, and on the node map from a source of the same key, mapped and allocator types, it relinks the element's node, as `std::unordered_map::merge` does: nothing is allocated, built or freed, and a pointer or reference to a merged element stays valid, now into the destination (Huly QB-1004; QB-372's first version still rebuilt every element in a new node). A node map of other types moves each element. The flat map and set, which had no `merge`, move each element in: a flat table relocates its elements anyway, so no pointer into one survives an insertion. A set merges from a set of its own element type, as `std::unordered_set::merge` does.
- **`bucket(k)`** compiles on the node map and set, and is below `bucket_count()` on every table, an empty one included: an empty table counts one bucket, node or flat. Upstream called a member template that does not exist, and an empty flat table counted no bucket while `bucket(k)` answered 0 or 1 (Huly QB-1004).
- **Moves across unequal allocators.** Two members can meet an allocator that does not compare equal to the source's: the allocator-extended move constructor, and a move assignment whose allocator does not propagate. Each now moves the elements one by one into storage the destination's allocator owns. The assignment also installs the source's hasher and equality before it re-inserts. Upstream stole the storage anyway and later freed it through the wrong allocator, and it re-inserted with the old hasher, so keys could not be found. Both members are `noexcept` only when that path cannot be taken. With `std::allocator`, which is always equal, they are the same pointer steal as before.

Upstream's third table, `bytell_hash_map.hpp`, is no longer shipped. qb never used it, and it placed over-aligned value types in storage aligned only for `unsigned char`.

<!-- src: qb/src/qb/vendor/ska_hash/unordered_map.hpp:186-216, :241-283, :509-536, :784-830, :1655-1683, :1710-1718, :1760-1772 -->
<!-- src: qb/src/qb/vendor/ska_hash/flat_hash_map.hpp:502-529, :549-580, :947-962, :2823-2845, :2872-2886, :2924-2944 -->

### Custom keys

`qb::hash_combine` folds several values into one hash, so a struct key needs no hand-rolled mixing:

```cpp
#include <qb/utility/functional.h>

struct MyKey {
    int         id;
    std::string name;
    bool operator==(const MyKey &) const = default;
};

template <>
struct std::hash<MyKey> {
    std::size_t operator()(const MyKey &k) const { return qb::hash_combine(k.id, k.name); }
};
```
<!-- src: qb/src/qb/utility/functional.h:74-79 -->

It is `constexpr` and `noexcept`, and folds each value with the usual `0x9e3779b9` mix (`qb/src/qb/utility/functional.h:42-44`). It is a *combiner*, not a cryptographic or DoS-resistant hash; a map keyed on attacker-controlled data needs a keyed hash, not this.

## Case-insensitive maps

HTTP header names are case-insensitive, and so are URI query keys in qb. Rather than lowercasing at every call site, `icase_basic_map` wraps any map type and normalises the key on the way in and out:

```cpp
namespace qb {
template <class Map, class Trait = string_to_lower> class icase_basic_map;

template <class Value, class Trait = string_to_lower>
using icase_map           = icase_basic_map<std::map<std::string, Value, std::less<>>, Trait>;
template <class Value, class Trait = string_to_lower>
using icase_unordered_map = icase_basic_map<qb::unordered_map<std::string, Value, string_hash, std::equal_to<>>, Trait>;
}
```
<!-- src: qb/src/qb/system/container/unordered_map.h:495-496, :846-859 -->

```cpp
qb::icase_unordered_map<int> headers;
headers["Content-Length"] = 42;
headers["content-length"];        // 42 — the same entry
headers.has("CONTENT-LENGTH");    // true
```

Five things to know about it:

- **The stored key is the lowercased one.** With the default trait, `emplace`, `try_emplace` and `operator[]` fold a key before passing it to the base map. The `emplace` branches use `icase_fold_string` for eligible strings and `convert_key` for other default-trait keys (`qb/src/qb/system/container/unordered_map.h:617-627`). Iteration returns the folded keys. A `std::string` given as a non-const rvalue is given up: the map folds it where the caller holds it (`detail::icase_lower_in_place`, which writes only the bytes it changes) and moves it in, building no string, where an lvalue is copied first (Huly QB-1216). When the map already holds that key, `try_emplace` and `operator[]` leave it with the caller, not moved from but folded, and `emplace` leaves it as the base map's `emplace` leaves an argument it does not insert (`qb::unordered_map` only reads it). `string_to_lower::convert`, for a direct caller, keeps its three overloads of 3.3 and returns a folded copy, of an rvalue too (`:237-270`). Under the default trait a lookup never consumes the key it is given, whatever its value category. If you must reproduce the original spelling on the wire, store it in the value. A lookup — `find`, `has`, `at`, `erase(key)` (the last at `:765-774`) — builds no string at all: the key is folded eight bytes at a time into a stack buffer (`string_to_lower::fold`, the folding path at `:548-569`) and looked up as a `std::string_view` through the maps' transparent functors (`qb::string_hash`, whose values are `std::hash<std::string>`'s, with `std::equal_to<>`; `std::less<>` for `icase_map`); only a key longer than that buffer, or a base map without heterogeneous lookup, converts. `lookup_fold_capacity` names the bound -- 128 bytes, or 0 for a map that converts every key -- for a caller that must not allocate (Huly QB-1068). Every key form is folded, a `const std::string` included: until 3.3 that one reached the base map's own `erase(const key_type &)`, which looks the key up unfolded, so the entry stayed (Huly QB-279).
- **The conversion is ASCII-only.** `string_to_lower::fold` maps `'A'`–`'Z'` and leaves every other byte alone (`qb/src/qb/system/container/unordered_map.h:196-220`). That is correct for HTTP field names and wrong for arbitrary Unicode, deliberately.
- **A `fold` serves the `convert` it was written beside.** `Trait::convert` builds the stored key; `Trait::fold` and `Trait::fold_in_place` are the two shortcuts above, and they must fold as `convert` does. A trait that keeps the `fold` of its base and declares a `convert` of its own has parted the two: the map calls that `convert` on every path, insert and lookup alike, and `lookup_fold_capacity` is 0, so every form of a key meets the same entry, at one `std::string` a lookup -- an allocation for a key past the small-string capacity. In 3.3 such a trait had its lookups of up to 128 bytes folded by the inherited ASCII `fold`, and they missed every key its `convert` had stored otherwise (Huly QB-1284). Every other trait is served as in 3.3, its short lookups by its `fold`: one that declares neither anew (`struct my_trait : qb::string_to_lower {}`), one that declares both, one that imports the converters with `using` and adds one for keys of its own, one that derives from no `string_to_lower` (the rule, `qb/src/qb/system/container/unordered_map.h:329-344`). A build with assertions compares `fold` with `convert` on each key such a lookup folds, unless the two are known to agree, and stops where they differ (`:548-569`). When a `convert` of your own agrees with the `fold` it keeps, say so inside the trait: `using folds_as = my_trait;` (`:301-304`). `fold` then serves its lookups, and the map also takes the trait's `fold_in_place(char *, std::size_t)`, if it offers one, for a `std::string` given up to an insert (`:436-441`); without that name a function called `fold_in_place` is yours, and the map never calls it. A trait derived from one that names itself inherits the name, which then says whose folds it has and never that they are its own.
- **`has(key)` is the membership test** (`qb/src/qb/system/container/unordered_map.h:741-745`). The base map's `count` and `contains` are not among the re-exported members — deliberately, and the point sharpened in 3.0 when the fork gained a `contains()`: there is still no way to reach a lookup that skips the key conversion, which is the whole reason the inheritance is private.
- **Inheritance is private**, and only a hand-picked set of base members is re-exported: `begin`, `cbegin`, `cend`, `clear`, `empty`, `end`, `size` (`qb/src/qb/system/container/unordered_map.h:798-804`). Anything not on that list is intentionally unreachable, because reaching it would skip the key conversion. `erase` is not re-exported for that very reason — the base set includes the key form — but spelled out: the folding key form, and the position and range forms (`:781-784`, `:792-795`), which take a `const_iterator` (an `iterator` converts).

`convert_key(k)` is available as a static helper when you need the normalised form outside a map operation (`qb/src/qb/system/container/unordered_map.h:813-827`). It builds a `std::string`, so it can throw `std::bad_alloc`; until 3.3 it was `noexcept`, which turned that failure into `std::terminate()`, and so were the map's move members whatever the base map's move does -- MSVC's `std::map` allocates in its move constructor. Both are now as nothrow as what they run (Huly QB-1074).

## `qb::string<N>` — the reason the first example in the README is not `std::string`

```cpp
template <std::size_t _Size = 30>
class string : public std::array<char, _Size + 1> { … };
```
<!-- src: qb/src/qb/string.h:130-131 -->

An inline, `std::array`-backed string with a compile-time capacity and a length field. No heap allocation, no pointer, and — the property that matters most — **no pointer into itself**.

That last point is why events use it. qb relocates an event with raw `memcpy` and abandons the source without running a destructor there, so an event payload must be trivially *relocatable*: no member may hold a pointer into its own storage. A short `std::string` on libstdc++ violates that (its `_M_p` addresses its own internal buffer), which corrupts on Linux and is structurally invisible under libc++ on macOS. `qb::string<N>` cannot: measured on this checkout, `std::is_trivially_copyable_v<qb::string<64>>` and `std::is_trivially_destructible_v<qb::string<64>>` are both true. The full relocation contract is on [Core invariants](../7_reference/core_invariants.md#events-must-be-trivially-relocatable).

```cpp
#include <qb/string.h>

qb::string<32> name = "actor-42";   // stored inline, no allocation
name.append("-worker");             // "actor-42-worker", size() == 15
name.c_str();                       // NUL-terminated, always
name.size();                        // current length
name.capacity();                    // 32 — the compile-time maximum, == max_size()
```

### Layout

The length field uses the smallest unsigned type that can hold `N + 1`: `uint8_t`, `uint16_t`, or `std::size_t` (`qb/src/qb/string.h:63-83`, `:135`). Measured sizes on this checkout:

| Type | `sizeof` | Why |
|---|---|---|
| `qb::string<8>` | 10 | 9 bytes of array + `uint8_t` |
| `qb::string<30>` | 32 | 31 + `uint8_t` |
| `qb::string<64>` | 66 | 65 + `uint8_t` |
| `qb::string<300>` | 304 | 301 + `uint16_t` + padding |
| `qb::string<70000>` | 70016 | 70001 + `std::size_t` + padding |

The `+ 1` is the NUL terminator, which is always written and never counted by `size()`. `capacity()` and `max_size()` both return `N` — the usable character count, excluding the terminator (`qb/src/qb/string.h:647-660`).

### It truncates, it never throws and it never grows

Every mutating entry point clamps to the free room rather than failing:

```cpp
qb::string<8> s = "abcdefghIJKL";   // 12 characters into a capacity of 8
s.c_str();                          // "abcdefgh"
s.size();                           // 8
```

`assign` clamps the copy length with `std::min(size, _Size)` (`qb/src/qb/string.h:287-297`).

Both `append` overloads clamp on the *free room* rather than on `_size + len` — deliberately, because the sum wraps for a hostile length and the wrapped difference would overrun the fixed buffer (`qb/src/qb/string.h:940-955`, `:975-987`).

`push_back` is a no-op at capacity (`qb/src/qb/string.h:994-1001`).

There is no signal. Size the capacity to your worst case, and if truncation would be a correctness bug, check the length before assigning.

### The rest of the surface

Familiar `std::string` shape: `at` (bounds-checked, throws `std::out_of_range`), `operator[]` (unchecked), `front`, `back`, `data`, `c_str`, iterators, `substr`, `compare`, `find`/`rfind`, `starts_with`/`ends_with`/`contains`, `operator+`/`+=`, and stream `<<`/`>>`. Two implicit conversions make it interoperate with the standard library without a cast: to `std::string` and to `std::string_view` (`qb/src/qb/string.h:414-425`).

The value is the first `size()` characters, not the bytes up to the first NUL: `assign(ptr, len)` keeps an interior `'\0'`, and every comparison, search and stream insertion works on the whole length, as `std::string`'s do — `"a\0b"` (three characters) equals neither `"a"` nor `"a\0c"`, and `find` sees past the `'\0'`. An operand given as `const char*` is read up to its NUL, as `std::string` reads one, and so is any char array — a literal, a const array or a buffer — but never past the array, by every member and operator that takes a C string: the constructor, `assign`, `operator=`, `compare`, `find`, `rfind`, `append`, `+=`, `starts_with`, `ends_with`, `contains`, the six comparisons with the array on either side, and `operator+` on either side. `char buf[32] = "abc"` is the three characters `abc`, and an array without a NUL is read whole: each takes it in a bounded array form, where it used to take the `const char*` form and its `strlen`, which read on past it (Huly QB-1002). `c_str()` stays NUL-terminated for C interfaces, which see the string only up to its first interior NUL (`qb/src/qb/string.h:122-126`).

`find` answers what `std::string::find` answers, an empty needle included: it is found at every position up to `size()`, so an empty string `contains("")`. `operator>>` reads one word as `std::string`'s does — leading white space skipped, `width()` honoured and reset — and keeps its first `N` characters, dropping the rest of the word as it reads it: a long token is never buffered whole (Huly QB-1002). It sets the string as `std::string`'s extraction does: left as it was when nothing but white space is left (`failbit`), else what was read — nothing at a white space a `noskipws` stream cannot skip (`failbit`). Both stream operators are `noexcept`: a stream whose `exceptions()` asked for a throw keeps the failure in its state, and its next operation throws.

`operator+` on two `qb::string`s returns a `string<std::max(_Size1, _Size2)>` (`qb/src/qb/string.h:1463-1469`) — so concatenating two full strings of the same capacity truncates. Build with `append` into a big enough target when the result must be complete.

One implementation detail is worth knowing because it is a real hazard elsewhere: `find(char)` uses `std::memchr`, bounded by `_size`, rather than `strchr`. `strchr` is unbounded and needs a terminator, so it can scan past the live characters into the rest of the fixed buffer *before* the result is range-checked — the over-read has already happened by then (`qb/src/qb/string.h:831-843`).

## `qb::ring_buffer<T, N, Overwrite>`

```cpp
#include <qb/system/container/ring_buffer.h>

template <typename T, size_t N, bool Overwrite = true>
class ring_buffer;
```
<!-- src: qb/src/qb/system/container/ring_buffer.h:50-51 -->

A fixed-capacity circular FIFO with `push_back` / `pop_front` / `front` / `back` / `operator[]`, forward iterators, `empty()`, `full()`, `size()` and `capacity()` (`qb/src/qb/system/container/ring_buffer.h:227-241`). Storage is inline — `N` slots of raw aligned bytes with placement construction — so a full buffer performs no allocation. `N > 0` is a `static_assert` (`qb/src/qb/system/container/ring_buffer.h:232`).

The `Overwrite` parameter is the whole policy: at capacity, `true` (the default) drops the oldest element to make room, `false` makes `push_back` a no-op (`qb/src/qb/system/container/ring_buffer.h:293-298`). Pick deliberately — a sliding-window metric wants `true`, a bounded work queue almost never does. At capacity the replacement is built before the oldest element is evicted, so a throwing constructor leaves the buffer untouched and the value pushed may be an element of the buffer itself — `push_back(front())` is valid; when `T`'s move constructor may throw, the eviction happens first and a throw leaves `capacity() - 1` live elements (3.3, Huly QB-278).

**It is an offered utility, not engine machinery.** Nothing in `qb/src` or the modules instantiates it; it is here for your code, and `qb/tests/core/unit/container/ring-buffer.cpp` holds its contract. Its one demonstrator is `examples/02-io/11-logging-and-metrics.cpp`, which keeps a rolling latency window in a `qb::ring_buffer<std::uint64_t, 64>` — `Overwrite = true`, so the oldest sample is evicted at capacity — and reads its live sample count with `size()`. Do not read it as a description of how the engine buffers anything — the engine's queues are the [pipe](./buffers.md) and the [lock-free rings](./concurrency_primitives.md), which are different types with different contracts. It is also **not** thread-safe: single-threaded use, or your own lock.

## `qb::growable_ring<T>`

```cpp
#include <qb/system/container/growable_ring.h>

template <typename T>
class growable_ring;
```
<!-- src: qb/src/qb/system/container/growable_ring.h:63-64 -->

A growable single-thread FIFO: a power-of-two buffer over storage aligned for `T`, doubled when full, one allocation per doubling and none per element. Relocation uses `std::move_if_noexcept`: copying gives the strong rollback guarantee when a move may throw, and a nothrow move cannot fail. A noncopyable `T` whose move may throw has only the basic guarantee — the ring remains valid, but elements moved before the exception may be left moved-from. It never shrinks -- a ring that held a burst keeps that capacity until it is destroyed, and everything it sits in dies with its owner -- and an `emplace_back` argument may name an element of the ring: the value is built before the growth moves what it refers to. Deque-shaped — `emplace_back` / `push_back` / `pop_front` / `front` / `operator[]`, forward iterators, `erase(it)`, `erase_at(i)` (order-preserving, O(n) from `i`), `clear`, `size`, `empty`, `capacity` — and it destroys what it still holds when it goes (`qb/src/qb/system/container/growable_ring.h:54-61`, `:103-140`, `:277-370`).

**It is engine machinery, born of a measurement (Huly QB-215).** The coroutine layer queued its chunks and its parked waiters in `std::deque`s; libstdc++ packs 512 bytes per deque block, MSVC's STL packs one element per block for any type wider than 8 bytes and two for a `std::coroutine_handle<>` — a heap allocation and a free per chunk or per park on Windows. The ring is what `ask_stream` buffers its chunks in — the `queue` of its `stream_state` (`qb/src/qb/core/patterns/streaming.h:107-108`), what a `channel<T>` buffers its values in (`qb/src/qb/io/async/coroutine/channel.h:1482`; its parked receivers -- since Huly QB-1284 -- and, since Huly QB-273, its parked senders and its `select()` registrations are intrusive lists whose nodes live in the awaiters, so parking there allocates nothing and leaving is one unlink), and where `semaphore`, `async_mutex`, `async_rw_lock` and `async_event` park their waiters (`qb/src/qb/io/async/coroutine/sync.h:418`, `:667`, `:1010-1011`, `:1346`). Measured on Windows/MSVC against the deque: the ask-cost probe's `stream` mode 72 → 36 ns per chunk (a bare push is 32), `async_mutex` −17 to −25 % and `async_rw_lock` write −16 to −22 % from 8 parked coroutines up, `channel::try_send` / `try_recv` −16 to −25 %; on WSL2 g++-14, where the deque was already amortised, the probe's `stream` mode is flat (24.7 → 24.7 ns), `channel::try_send` / `try_recv` −27 to −30 % from 1024 messages up (past 64 elements a deque walks its block map on every push and pop, a ring bumps a pointer) and every sync primitive sits within the ±3 % band an untouched `std::vector` cell draws on the same binary. Single-thread by contract, like everything it sits in.

## Pitfalls

- **`qb::string<N>` truncates silently.** Assigning or appending past `N` clamps; nothing throws and nothing reports it (`qb/src/qb/string.h:287-297`). This is the one that bites, because a path or a name that fits in your tests will not fit in production.
- **`operator+` truncates too**, at `std::max` of the two capacities (`qb/src/qb/string.h:1463-1469`).
- **An `icase_*` map stores the lowercased key.** Iterating it will not give you back the casing you inserted (`qb/src/qb/system/container/unordered_map.h:616-627`).
- **An `icase_*` trait that redefines `convert` and inherits `fold` is served by its `convert` alone**: correct on every path, and one `std::string` a lookup. If the two agree, `using folds_as = <the trait>;` in the trait gives its lookups the stack fold back.
- **`icase_*` lowercasing is ASCII-only** (`qb/src/qb/system/container/unordered_map.h:130-133`). Correct for HTTP field names; not a Unicode case-folding.
- **Node stability is not reentrancy safety.** A reference into a `qb::unordered_map` survives a rehash and does *not* survive an `erase` of that entry from a callback you invoked while holding it.
- **`unordered_flat_map` invalidates references on rehash.** Reach for it only when you copy values out; if you are unsure which you have, you want `qb::unordered_map`.
- **Do not make the `unordered_map` alias conditional on a build macro**, for any reason, including debugger pretty-printers (`qb/src/qb/system/container/unordered_map.h:83-101`). It is the layout of a public type.
- **`ring_buffer` with `Overwrite = true` loses data by design.** The default is the lossy one.
- **None of these containers is thread-safe.** Every one of them belongs to exactly one thread, which in qb means one `VirtualCore`.

## See also

- [Foundations overview](./README.md) — the rest of the layer.
- [The pipe](./buffers.md) — the buffer these sit beside, and where `qb::string<N>` gets written when an event is serialised.
- [Core invariants](../7_reference/core_invariants.md) — the relocation contract that makes `qb::string<N>` the right choice inside an event.
- [ABI and the build fingerprint](./abi_and_build_fingerprint.md) — why a public type's identity must not depend on a build macro.
- [Encoding and conversion](./encoding.md) — `qb::to_number` for turning a header value into a number.
