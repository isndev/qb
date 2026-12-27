/**
 * @file qb/core/Event.h
 * @brief Event system for the QB Actor Framework
 *
 * This file defines the event system used by the QB Actor Framework for
 * communication between actors. It includes the base Event class and several
 * specialized event types for different purposes, including quality of service
 * levels, service events, and system events like kill and signal events.
 *
 * Events are the primary means of communication between actors, ensuring
 * isolation and thread safety in the actor system.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *         http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 * @ingroup Core
 */

#ifndef QB_EVENT_H
#define QB_EVENT_H
#include <atomic>
#include <bit> // detail::event_wire: std::bit_cast, std::endian
#include <bitset>
#include <cstddef> // detail::event_wire: offsetof
#include <cstring> // detail::prepare_event_storage
#include <limits>  // Event::NoCoreScope
#include <qb/system/allocator/pipe.h>
#include <qb/system/allocator/segmented_pipe.h>
// Explicit, though qb/system/allocator/pipe.h already reaches it: qb::Event is the type whose
// layout the cache-line axis moves, and every user event derives from it, so the header that
// declares it states its own link-time ABI contract rather than inheriting it by accident.
#include <qb/utility/abi.h>
#include <typeinfo>
#include <utility>
// detail::event_wire preserves both complete identities and copies in 16-byte chunks (see its doc block).
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define QB_EVENT_WIRE_SSE2 1
#elif defined(__aarch64__) || defined(_M_ARM64)
#if defined(_MSC_VER) && !defined(__clang__) // clang-cl refuses MSVC's header and has its own
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#define QB_EVENT_WIRE_NEON 1
#endif
// include from qb
#include "ActorId.h"
#include "ICallback.h"

namespace qb {

namespace detail {
/**
 * @brief Global, monotonically-increasing counter of distinct C++ types
 *        registered in the event/service system.
 * @details
 * The legacy implementation derived the per-type `TypeId` from
 * the low 16 bits of the address of a static data member. With ASLR that is
 * effectively a random draw from 0..65535, and the birthday paradox makes
 * collisions ~50% likely around ~300 types in a single process. A silent
 * collision silently breaks event routing (two distinct types collapse to the
 * same slot in `router::memh`).
 *
 * The new strategy mirrors the `ServiceActor` registration fix (2.3): each
 * distinct `T` triggers a *single* post-increment of this atomic through the
 * magic-static barrier in `type_id_for<T>`. The resulting ID space is
 * sequential, dense and deterministic; collisions are impossible unless the
 * application registers strictly more than `std::numeric_limits<TypeId>::max()`
 * (65535) distinct event/service types — several orders of magnitude beyond
 * any realistic codebase.
 *
 * @warning The boundary is GUARDED since 3.3 (Huly QB-60): registering a type when 65535 ids
 *          have been drawn prints which type could not be registered and aborts (fail-stop,
 *          in `register_type_id`, Event.cpp -- a cold path, run once per type). Unguarded, the
 *          `uint16_t` `TypeId` (ActorId.h:73) wrapped *inside* the atomic onto the framework's
 *          own reserved ids. Measured, by forcing the counter to 65534:
 *
 *              type_id<TA1> = 65535
 *              type_id<TA2> = 0      <- 65536 narrowed onto the 'unregistered' sentinel
 *              type_id<TA3> = 1      <- 65537 narrowed onto qb::KillEvent
 *              COLLIDES(TA3, KillEvent)? *** YES ***
 *              event_type_name(1) now reports 3TA3 (was N2qb9KillEventE)
 *
 *          A user event aliased onto `KillEvent` was delivered to the kill handler. Widening the
 *          counter is not an option (`sizeof(Event::Header) == 4` is asserted, and the name table
 *          holds one slot per possible id).
 */
QB_ABI_ANCHOR inline std::atomic<TypeId> _type_id_counter{0};

/**
 * @brief One entry of the process-wide type-id registry: the storage `type_id_for<T>()` donates.
 * @details Trivially destructible and constant-initialised, so the block-scope static that
 *          provides it needs no guard variable and no `__cxa_atexit`, and stays valid through
 *          static destruction — the same properties the name table in `Event.cpp` relies on.
 */
struct type_id_slot {
    type_id_slot *next; /**< Intrusive link; written by `register_type_id`. */
    char const   *name; /**< `typeid(T).name()` of the type that owns this slot. */
    TypeId        id;   /**< The id assigned to that type. */
};

/**
 * @brief Head of the process-wide registry of assigned type ids.
 * @details
 * **Why identity cannot be a magic static alone.** `type_id_for<T>()`'s `static const TypeId id`
 * is a *block-scope* static: vague linkage, one definition kept per program — as long as the
 * copies coalesce. `-fvisibility=hidden` in any consumer stops that, and unlike a namespace-scope
 * `inline` variable it **cannot be annotated back**: measured on this machine, a plugin compiled
 * `-fvisibility=hidden` exports **0** of the 8 magic statics its default-visibility twin exports,
 * and `__attribute__((visibility("default")))` on the variable *or* on the enclosing function is
 * accepted without a warning and changes nothing (`nm -m` still says `weak external`, the export
 * trie still says no). The result was two id spaces:
 *
 * ```
 *   plugin default visibility (control)     plugin -fvisibility=hidden
 *   host: KillEvent=1  SignalEvent=2        host: KillEvent=1  SignalEvent=2
 *   plug: KillEvent=1  Noop=7               plug: KillEvent=1  Noop=2   <-- COLLISION
 * ```
 *
 * i.e. exactly what this file's `_type_id_counter` comment calls "silently breaks event routing".
 *
 * **What this fixes it with.** The magic static stops *being* the identity and becomes a per-image
 * **cache** of it. The identity lives in this list, a namespace-scope `inline` variable — which
 * `QB_ABI_ANCHOR` *can* keep exported and coalescing — so a second image whose own magic static
 * forked still walks the one shared list, finds `T` by name, and returns the id already assigned.
 * That also covers the case annotation can never reach: two *separate* copies of `libqb-core.a`,
 * each with its own `Event.cpp` name table.
 *
 * **Cost.** `nullptr` is a constant initialiser, so this adds no `__mod_init_func` and nothing to
 * order (the property `Event.cpp` documents). The walk is
 * O(registered types) and runs **once per type per image**, from the cold outlined initialiser;
 * the routing path still reads one already-initialised local static.
 *
 * @warning A slot is donated by a block-scope static inside the image that first registered the
 *          type, so unloading that image (`dlclose`) leaves a dangling link. Unloading an image
 *          that has used qb is unsupported for this and several older reasons (its watchers live
 *          in `listener::current`, its actors in the engine's routers).
 */
QB_ABI_ANCHOR inline std::atomic<type_id_slot *> _type_id_registry{nullptr};

/**
 * @brief Serialises registry insertion across every image in the process.
 * @details Registration is the cold path — once per type per image — so a spin is cheaper than
 *          anything that would need a constructor. A `std::mutex` could not be used here: it has
 *          a non-trivial constructor, and a dynamically-initialised anchor would reintroduce the
 *          static-initialisation-order hazard this registry is careful not to have. Default
 *          initialisation of `std::atomic_flag` is the clear state since C++20.
 */
QB_ABI_ANCHOR inline std::atomic_flag _type_id_registry_lock{};

/**
 * @brief Assign — or recover — the process-wide id of the type named `name`.
 * @details Defined out of line in `libqb-core` (`Event.cpp`). If `name` is already in
 *          `_type_id_registry`, its existing id is returned and `slot` is left untouched;
 *          otherwise `slot` is filled, published, and the drawn id recorded in the name table.
 *          Names are compared with `strcmp`, not by pointer: `typeid(T).name()` is a *different
 *          address* in each image once visibility is tightened, which is the very situation this
 *          exists to survive.
 * @param slot Storage donated by the caller's block-scope static; only touched on a miss.
 *             **Static storage duration is a hard precondition, not a preference**: on a miss the
 *             address of `slot` is linked into `_type_id_registry` permanently, so an automatic
 *             leaves a dangling node that every later registration walks. It is checked — in
 *             Debug, on POSIX, `Event.cpp` asserts that `&slot` is outside the calling thread's
 *             stack before publishing it. The check is compiled out under `NDEBUG` and cannot see
 *             a heap slot (equally wrong, but no portable predicate distinguishes heap from
 *             static), so it narrows the contract rather than closing it.
 * @param name `typeid(T).name()` — a link-time constant address, never a heap string. It is
 *             stored, not copied, so it must outlive the process too.
 * @return The id of `name`, stable for the lifetime of the process.
 */
TypeId register_type_id(type_id_slot &slot, char const *name) noexcept;

/**
 * @brief Record `name` as the human-readable name of the type that was assigned `id`.
 * @details
 * Back half of the side registry that replaced the Debug-only `const char *` event id.
 * Defined out of line in `libqb-core` (`Event.cpp`) over a **dense, direct-indexed table**:
 * ids are handed out by `_type_id_counter` as a dense sequence, and their domain is exactly
 * the `TypeId` domain, so a table with one slot per `TypeId` value resolves every id that
 * can ever exist in O(1) with no bounds check, no allocation, no mutex and no growth step.
 *
 * Out of line, not in this header, for two reasons. (1) A header-defined table is a *weak*
 * definition, and Mach-O refuses to place weak data in zero-fill: measured, an
 * `inline constinit std::array<std::atomic<char const *>, 65536>` costs **+512 KiB of file
 * size in every linked binary** (`__DATA,__data`), whereas the strong definition inside
 * `libqb-core` is `__bss` and costs 0 file bytes and one resident page. (2) It keeps the
 * table an implementation detail rather than an exported data symbol, which is what a
 * `QB_BUILD_SHARED_LIBS=ON` build on Windows would otherwise need `__declspec(dllimport)`
 * for — qb-core annotates no symbol today.
 *
 * @param id   The id just assigned to the type.
 * @param name `typeid(T).name()` — a link-time constant address, never a heap string.
 * @return `id`, unchanged, so the caller stays a one-expression initialiser.
 * @note Called exactly once per type per process, from inside the magic-static initialiser
 *       in `type_id_for<T>()`, i.e. from the outlined cold path. Nothing on a routing path
 *       calls it.
 */
TypeId register_type_name(TypeId id, char const *name) noexcept;

/**
 * @brief Reverse lookup: the human-readable name recorded for an assigned `TypeId`.
 * @details One direct-indexed atomic load. **Diagnostics only** — no routing path calls it,
 *          it is reached only from `LOG_*` sites that are already behind
 *          `nanolog::is_logged(level)`. Measured: it contributes 9 instructions
 *          (`adrp/add/add/ldapr/cmp/adrp/add/csel/str`) to the unroutable-event branch of
 *          `VirtualCore::__receive_events__`, where it inlines because `Event.cpp` is part
 *          of the same unity translation unit; the intrusive-list shape it replaced
 *          contributed a pointer-chasing walk instead.
 * @param id A value previously returned by `type_id_for<T>()` / `Event::getID()`.
 * @return The `typeid(T).name()` of the type owning `id`, or `"<unregistered>"`.
 */
[[nodiscard]] char const *type_name_for(TypeId id) noexcept;

/**
 * @brief Per-type, magic-static unique identifier.
 * @details
 * Running the registration inside the initialiser of a function-local static guarantees (per the
 * C++ standard) that it happens exactly once per `T` **per image**, even when multiple TUs race
 * on first instantiation. It is deliberately no longer once per *process*: since 3.0.0 the
 * initialiser asks `register_type_id` rather than drawing from `_type_id_counter` itself, so a
 * second image whose copy of this static failed to coalesce — the `-fvisibility=hidden` case
 * that block-scope statics cannot be annotated out of, see `_type_id_registry` — recovers the id
 * `T` already has instead of minting a colliding one.
 *
 * The same one-shot initialiser also records `typeid(T).name()` in the side registry. That is
 * what keeps a human-readable event name available after `Event::id_type` stopped *being* that
 * name — see `qb::event_type_name()`. The static is still a bare `TypeId`, so `id` is at offset 0
 * of an object whose size is 2: the guard test and the 16-bit load this function compiles to are
 * unchanged, and `typeid` materialises only inside the outlined cold initialiser, reached once
 * per type per image. `slot` is constant-initialised, so it costs zero-fill storage and no second
 * guard.
 *
 * @warning `T` must be a **complete** type. Before 3.0 this function never touched `typeid` in
 *          *either* build mode, so an incomplete `T` compiled everywhere it was reached through
 *          `qb::type_id<T>()` — `ServiceActor<Tag>`, `getServiceId<Tag>()`, `require<T>()`. It
 *          now fails in every build mode with `'typeid' of incomplete type`. (Only
 *          `Event::type_to_id<T>()` already rejected an incomplete `T`, and only in Debug, where
 *          it called `typeid(T).name()` directly.) Verified against 2.6 headers, both modes.
 */
template <typename T>
[[nodiscard]] QB_ABI_ANCHOR inline TypeId
type_id_for() noexcept {
    static type_id_slot        slot{}; // constant-initialised: no guard
    static std::atomic<TypeId> id{0};  // constant-initialised: no guard
    // A relaxed load and a cold first call, not a guarded `static const`: the guard's acquire load ran on
    // every push, send and reply (seven instructions a call), and sat between the event's construction and
    // `fill_event`, where the compiler keeps a store alive across an acquire -- the zero-initialised
    // dest/source of every event were stored, then stored again. Measured on Apple clang 21 / M4 Pro, a
    // one-core 1M-event burst: 3.45 -> 2.24 ns a push, 122 -> 100 instructions an event delivered
    // (savina/counting 1c +10 % against v3.2.1 with ActorId64's wider header, -20 % after).
    TypeId value = id.load(std::memory_order_relaxed);
    if (value == 0) [[unlikely]] {
        value = register_type_id(slot, typeid(T).name()); // idempotent under the registry's lock: racing threads agree
        id.store(value, std::memory_order_relaxed);
    }
    return value;
}

/**
 * @brief Debug-only: give an event's bucket range a deterministic value before the payload is
 *        constructed into it.
 * @param raw   First byte of the bucket range about to receive a placement-new'd event.
 * @param bytes `bucket_size * QB_LOCKFREE_EVENT_BUCKET_BYTES` — the exact range that cross-core
 *              delivery will `memcpy`, i.e. the range the guard scans.
 *
 * @details
 * This exists for `SharedCoreCommunication::send`'s self-pointer guard (`src/Main.cpp`), and it
 * is what makes that guard sound rather than merely suggestive.
 *
 * The guard scans the whole bucket range for a pointer-sized word addressing that same range.
 * It has to: cross-core delivery relocates the *whole* range with `memcpy`, and there is no way
 * to ask C++ which bytes a payload actually wrote. But an event's bucket range is normally NOT
 * fully written, in two ways that have nothing to do with the payload being self-referential:
 *
 *   - **dead bytes inside `sizeof(T)`** — e.g. a heap-backed `std::string` on libstdc++ leaves
 *     the tail of its 16-byte SSO buffer untouched; and
 *   - **tail padding / the `allocated_push` tail** beyond the last member.
 *
 * Those bytes come out of a pipe buffer that is reused across events and recycled by the heap
 * allocator, so they hold stale values — and a stale value that happens to address the range
 * makes the guard abort on a payload that is perfectly relocatable. Measured on Linux/libstdc++:
 * `qb-core-test-system-shutdown-saturation` aborted 2/30 with the offending word at offset 40
 * (dead tail of the string's SSO buffer) and at offset 56 (tail padding after the last member),
 * while the payload's only pointer — the string's `data()` at offset 16 — correctly addressed the
 * heap. ASan hid it by filling fresh allocations deterministically; macOS hid it because libc++
 * recomputes a short string's `data()` from `this`.
 *
 * Zeroing first removes the whole class: after this, the only way a word inside the range can
 * address the range is if the payload itself wrote it, which is exactly the hazard. It also makes
 * an uninitialised pointer member read as `nullptr` instead of stack/heap garbage.
 *
 * Debug-only on purpose. The guard is `#ifndef NDEBUG`, so release would pay a per-event `memset`
 * on the hot enqueue path for a check it does not compile in.
 */
inline void
prepare_event_storage([[maybe_unused]] void *const raw, [[maybe_unused]] std::size_t const bytes) noexcept {
#ifndef NDEBUG // abi-lint: allow 53141c5fc9aa zeroes event buckets, storage in every mode: read by the Debug guard, and by a member read unset
    std::memset(raw, 0, bytes);
#endif
}

struct event_wire; // defined after qb::Event: complete identities copied in 16-byte chunks
} // namespace detail

/**
 * @struct type
 * @brief Tag template kept for source compatibility with legacy code.
 * @details
 * The original design encoded per-type identity in `&type<T>::id`. Identity
 * is now provided by `detail::type_id_for<T>()` (a dense counter-based ID),
 * but this empty tag is preserved so downstream code that may partial-
 * specialise `qb::type<T>` for traits continues to build unchanged.
 *
 * @tparam T The type to identify
 * @ingroup EventCore
 */
template <typename T>
struct type {
    inline static const char id = 0;
};

/**
 * @brief Return a unique 16-bit identifier for type `T`.
 * @details
 * Assigns a dense, collision-free `TypeId` the first time this function is
 * instantiated for `T` within the process. Identity is stable for the entire
 * program lifetime and safe across concurrent first calls (the magic-static
 * init barrier serialises the counter bump). Replaces the address-based
 * narrowing that was subject to ASLR collisions.
 *
 * @tparam T The type to get an identifier for
 * @return A unique `TypeId` corresponding to the type `T`
 * @warning `T` must be a **complete** type in every build mode since 3.0 — the id assignment also
 *          records `typeid(T).name()`. `qb::ServiceActor<struct MyTag>` therefore no longer
 *          compiles: that spelling only *declares* the tag. Write `struct MyTag {};` first.
 * @ingroup EventCore
 */
template <typename T>
[[nodiscard]] inline TypeId
type_id() noexcept {
    return detail::type_id_for<T>();
}

/*!
 * @class Event
 * @ingroup EventCore
 * @brief Base class for all events in the actor system
 * @details
 * Event provides the base functionality for event identification, routing,
 * and quality of service. It is the foundation for all event types in the
 * actor system.
 */
class QB_LOCKFREE_CACHELINE_ALIGNMENT Event {
    friend class SharedCoreCommunication;
    friend class VirtualCore;
    friend class Actor;
    friend class Pipe;
    friend struct EventQOS0;
    friend struct ServiceEvent;
    friend struct detail::event_wire;

public:
    using id_handler_type = ActorId;

    /*!
     * @brief Routing key of an event — the same 16-bit type id in **every** build mode.
     * @details Until 3.0 this was `EventId` under `NDEBUG` and `const char *` otherwise, which
     *          put `id` at offset 6 (2 bytes) in Release and offset 8 (8 bytes, 8-aligned) in
     *          Debug, and therefore `dest`/`source` at 8/12 vs 16/20. Cross-core events are
     *          memcpy-relocated (`VirtualCore.cpp`, `reinterpret_cast<Event *>(buckets.data())`)
     *          and `libqb-core` is an installable package, so a consumer compiled with the other
     *          `NDEBUG` read `dest` at the wrong offset and routed to a garbage `ActorId`,
     *          silently. One representation, one layout.
     *
     *          The human-readable name did not go away — it moved to the side registry that
     *          `qb::detail::type_id_for<T>` fills when it assigns the id: see `type_to_name()`
     *          and `qb::event_type_name()`.
     */
    using id_type = EventId;
    /*!
     * @brief Get the type identifier at compile time
     * @tparam T Type to get the ID for
     * @return Type identifier for the specified type
     * @details Delegates to the collision-free, magic-static counter in
     *          `qb::detail::type_id_for<T>()`. The previous
     *          ASLR-derived address narrowing is gone; event routing via
     *          `router::memh` is now immune to `EventId` collisions up to
     *          the 65535 distinct-types ceiling.
     * @warning `T` must be a complete type; see `qb::detail::type_id_for<T>()`.
     */
    template <typename T>
    [[nodiscard]] static id_type
    type_to_id() noexcept {
        return qb::detail::type_id_for<T>();
    }
    /*!
     * @brief Get the human-readable name of an event type.
     * @tparam T Type to get the name for
     * @return `typeid(T).name()` — a link-time constant string, valid for the whole program.
     * @details What the Debug-only `const char *` id used to give by *being* the id. It is now a
     *          separate lookup, which is exactly why the on-the-wire layout no longer depends on
     *          `NDEBUG`. Available in every build mode; diagnostics only — nothing on the dispatch
     *          path reads it. The result is Itanium-mangled (`N2qb9KillEventE`), exactly as the
     *          Debug id printed before.
     */
    template <typename T>
    [[nodiscard]] static char const *
    type_to_name() noexcept {
        return typeid(T).name();
    }

private:
    union Header {
        /**
         * @brief Bit-field view of the 4-byte header word.
         * @details The bit-fields **must** live in a named struct member, never as bare union
         *          members: in a union every member is allocated at offset 0, and each bit-field
         *          declarator is its own member — so `alive` (bit 0), `qos` (bits 0-1) and
         *          `factor` (bits 0-4) would all alias one another **and** `prot[0]`. Writing
         *          `alive` would rewrite `qos`, `EventQOS0`'s `qos = 0` would clear `alive`, and
         *          the `'q'` of the magic would be mutated on every reply()/forward().
         *
         *          Inside a struct the `: 16, : 8` padding declarators do their job and place
         *          `alive` at bit 24 — i.e. `prot[3]`, the one byte the default member
         *          initializer below actually encodes (`4` → `qos = 2`, `<< 3` → `factor =
         *          bucket_bytes / 16`, `alive = 0`). `prot[0..2]` ("qb\0") stays an untouched
         *          magic for the whole life of the event.
         */
        struct {
            uint32_t : 16, : 8, alive : 1, qos : 2, factor : 5;
        } bits;
        uint8_t prot[4] = {'q', 'b', '\0', 4 | ((QB_LOCKFREE_EVENT_BUCKET_BYTES / 16) << 3)};
    } state;
    uint16_t bucket_size;
    id_type  id;
    // for users
    id_handler_type dest;
    id_handler_type source;

    //    Event &operator=(Event const &) = default;

public:
    Event() = default;

    /*!
     * @brief Check if the event is still alive and can be processed
     * @return true if the event is alive and ready for processing, false otherwise
     */
    [[nodiscard]] inline bool
    is_alive() const noexcept {
        return state.bits.alive;
    }
    /*!
     * @brief Framework-internal: raise `alive` on an event whose bytes the core is done with.
     * @details Called by the router just before it destroys an event (`router::internal::mark_disposed`)
     *          and by the activation stash once it owns a copy, so that a later walk of an interrupted
     *          batch -- a core stopping on a handler's exception -- skips it instead of destroying it a
     *          second time. Same meaning as the flag `reply()`/`forward()` raise. Not for user code.
     */
    inline void
    __retire__() noexcept {
        state.bits.alive = 1;
    }
    /*!
     * @brief Get the event's type ID for event routing and handling
     * @return Type identifier of this event
     */
    [[nodiscard]] inline id_type
    getID() const noexcept {
        return id;
    }
    /*!
     * @brief Get the event's quality of service level
     * @return QoS level (0-2) where higher values indicate higher priority
     */
    [[nodiscard]] inline uint8_t
    getQOS() const noexcept {
        return state.bits.qos;
    }
    /*!
     * @brief Get the destination actor ID
     * @return ID of the destination actor that should receive this event
     * @details The full 64-bit representation is copied with `std::bit_cast`, preserving its
     *          generation, core and slot without member-wise reconstruction.
     */
    [[nodiscard]] inline id_handler_type
    getDestination() const noexcept {
        static_assert(sizeof(id_handler_type) == sizeof(std::uint64_t));
        return std::bit_cast<id_handler_type>(std::bit_cast<std::uint64_t>(dest));
    }
    /*!
     * @brief Get the source actor ID
     * @return ID of the source actor that sent this event
     * @details The complete 64-bit representation, as for `getDestination()`.
     */
    [[nodiscard]] inline id_handler_type
    getSource() const noexcept {
        return std::bit_cast<id_handler_type>(std::bit_cast<std::uint64_t>(source));
    }
    /*!
     * @brief Get the size of the event in bytes
     * @return Total size of the event in memory, a whole number of buckets; 0 for an event wider than the 65 535 buckets
     *         its header can say (a `Pipe::allocated_push` of 4 MiB at least, with the default 64-byte bucket): an event
     *         that may be so wide carries the length of its payload in a member
     */
    [[nodiscard]] inline std::size_t
    getSize() const noexcept {
        return static_cast<std::size_t>(bucket_size) * QB_LOCKFREE_EVENT_BUCKET_BYTES;
    }

    /**
     * @private
     * @brief The router's report of a unicast it could not deliver: no handler subscribed under
     *        the destination id.
     * @details Called only from that already-cold branch of `qb::router::semh::route` (and the
     *          default events' resolver), found by `qb::router::internal::reports_undelivered` -- a router over any
     *          other event type compiles exactly as before. Out of line (VirtualCore.cpp): it hands
     *          the event to the calling core's dead-letter path (Huly QB-163), and does nothing on a
     *          thread that runs no core. The event is disposed by the router afterwards, as before.
     */
    static QB_NOINLINE QB_COLD void __undelivered__(Event &event) noexcept;

    /**
     * @private
     * @brief What a thread that fans a broadcast out knows of it. `core`: the index of the core the thread runs, `NoCoreScope`
     *        when it runs none, which `__broadcast_here__` compares the broadcast's core to (Huly QB-268). `reached`: the place,
     *        in the walk, of the handler it runs, or ran last (Huly QB-1284).
     * @details `core` is bound with `VirtualCore::_handler` by `VirtualCore::__bind_thread__`, its one writer, so
     *          the two cannot disagree; `inline` + QB_ABI_ANCHOR for the reason `_handler` is (one
     *          instance per thread across images). Read here only.
     *
     *          `reached` is written before each handler by the router (`qb::router::internal::places_handlers`) and by the
     *          default events' resolver, never for a unicast: `qb::io::async::detail::current_run()` tells one handler of the
     *          event from the next by it. In one object with `core`, which a broadcast has just read: a thread_local of
     *          its own would have its address found again, four instructions a broadcast on Linux arm64 and a call on macOS.
     */
    static constexpr CoreId NoCoreScope = (std::numeric_limits<CoreId>::max)();
    struct core_scope_t {
        CoreId      core;
        std::size_t reached;
    };
    QB_ABI_ANCHOR static inline thread_local core_scope_t __core_scope__ = {NoCoreScope, 0};

    /**
     * @private
     * @brief The cold half of `__broadcast_here__`: the broadcast names another core than the one this
     *        thread runs. Reports it to the calling core's dead-letter path as `not_found` (Huly QB-268);
     *        the router disposes it afterwards, as any event. Out of line (VirtualCore.cpp).
     */
    static QB_NOINLINE QB_COLD void __broadcast_elsewhere__(Event &event) noexcept;

    /**
     * @private
     * @brief The router's question before it fans a broadcast out: is it addressed to the calling core?
     * @details Every id outside the engine's core set aliases the first core's pipe and mailbox
     *          (`CoreSet::resolve` gives it index 0), so an event to a core the engine does not run
     *          lands on the first core. A unicast finds no actor there and is reported; a
     *          `BroadcastId(c)` naming such a core was fanned out to every actor of the first core
     *          (Huly QB-268). Asked from the broadcast branch of `qb::router::semh` -- found by
     *          `qb::router::internal::scopes_broadcast`, a router over any other event type compiles
     *          exactly as before -- and of the default events' resolver. `false` when the broadcast
     *          names another core than the calling one: it is then reported as a `not_found` dead
     *          letter (`__broadcast_elsewhere__`), and the router disposes it as any event. `true` on a
     *          thread that runs no core. Inline: one compare of the broadcast's core with `__core_scope__.core`
     *          -- out of line, the call cost a broadcast receipt 3.4 ns on MSVC (+3.7 % on an
     *          eight-sink fan-out) for a question a compare answers.
     */
    [[nodiscard]] static bool
    __broadcast_here__(Event &event) noexcept {
        const CoreId scope = __core_scope__.core;
        if (likely(event.getDestination().index() == scope || scope == NoCoreScope)) [[likely]]
            return true;
        __broadcast_elsewhere__(event);
        return false;
    }
};

/*!
 * @brief Human-readable name of the event type behind a runtime `Event::id_type`.
 * @param id A value obtained from `Event::getID()`.
 * @return The registered `typeid(T).name()`, or `"<unregistered>"` if `id` names no type this
 *         process has ever assigned (a corrupted event, or the reserved id `0`).
 * @details This is the replacement for "in Debug the id *is* the name". One direct-indexed
 *          lookup, meant for log lines and assertions only — the router never calls it.
 * @ingroup EventCore
 */
[[nodiscard]] inline char const *
event_type_name(Event::id_type const id) noexcept {
    return detail::type_name_for(id);
}

/**
 * @typedef EventQOS2
 * @brief An alias OF `qb::Event`, not a distinct type — and QoS is a drop policy, not a dispatch priority.
 * @details `Event::Header::prot` already encodes `qos = 2`, so this names the base class itself. The field is
 * read in exactly ONE place and as a BINARY gate: the cross-core flush drops a `qos == 0` event on backpressure and
 * retries every other one (`VirtualCore.cpp:2285-2394`). Events drain FIFO whatever their QoS; nothing is processed "before".
 * @ingroup EventCore
 */
using EventQOS2 = Event;

/**
 * @typedef EventQOS1
 * @brief The SAME type as `EventQOS2` and as `qb::Event` — there is no middle QoS level to select.
 * @details `static_assert(std::is_same_v<EventQOS1, EventQOS2>)` holds: both are `using … = Event`, whose header carries
 * `qos = 2`. Writing `EventQOS1` selects nothing and changes nothing — prefer spelling `qb::Event`. `qb::EventQOS0` is
 * the only distinct QoS type, and the only one whose payload must be trivially destructible: see its own note below.
 * @ingroup EventCore
 */
using EventQOS1 = Event;

/*!
 * @struct EventQOS0
 * @ingroup EventCore
 * @brief Best-effort: the ONE event kind the cross-core flush may DROP undisposed, so its payload MUST be trivially destructible.
 */
struct EventQOS0 : public Event {
    EventQOS0() {
        state.bits.qos = 0;
    }
};

/*!
 * @class ServiceEvent
 * @ingroup EventCore
 * @brief Event type for service-to-service communication
 * @details
 * ServiceEvent extends the base Event class with additional functionality
 * for service-to-service communication, including event forwarding and
 * service-specific event identification.
 */
struct ServiceEvent : public Event {
    id_handler_type forward;
    id_type         service_event_id;

    /*!
     * @brief Mark the event as received and swap source/destination
     */
    inline void
    received() noexcept {
        std::swap(dest, forward);
        std::swap(id, service_event_id);
        live(true);
    }

    /*!
     * @brief Set the event's alive status
     * @param flag New alive status
     */
    inline void
    live(bool flag) noexcept {
        state.bits.alive = flag;
    }
};

namespace detail {
/*!
 * @brief Internal event transport operations for the 64-bit actor identity layout.
 * @details The occupied header is 24 bytes: state/count/type followed by two 64-bit
 *          identities. Local and reply copies clear the copied event's liveness bit;
 *          copy_transport_bucket preserves every byte, including that bit, and expects
 *          its caller to supply a transport-ready event. Reply/forward mark their original
 *          alive once its bytes have been copied.
 *          Rewrites preserve complete identities, including their generations. They do not
 *          promise the single-vector store shape of the former 16-byte occupied header.
 *          Payload bytes are copied unchanged, in complete allocator buckets.
 *
 *          The header says the event's width in 16 bits, 0 when it is above 65 535 buckets (`width_field`, Huly QB-1387).
 *          Only `Pipe::allocated_push` makes such an event, and no mailbox takes it: it is in a pipe always, wider than a
 *          segment, so in one of its own, whose header says the width (`buckets`).
 */
struct event_wire {
    static constexpr std::size_t header_bytes          = 16; // SIMD copy chunk, not the occupied header.
    static constexpr std::size_t occupied_header_bytes = 24;
    static constexpr uint32_t    alive_bit             = 1u << 24; // Event::Header::bits::alive (bit 24)

    static_assert(std::endian::native == std::endian::little, "event_wire composes the header word in little-endian lane order");
    static_assert(std::is_standard_layout_v<Event>, "the header is addressed by offset");
    static_assert(sizeof(Event::Header) == 4 && offsetof(Event, state) == 0);
    static_assert(offsetof(Event, bucket_size) == 4 && sizeof(Event::bucket_size) == 2);
    static_assert(offsetof(Event, id) == 6 && sizeof(Event::id) == 2);
    static_assert(offsetof(Event, dest) == 8 && sizeof(ActorId) == 8);
    static_assert(offsetof(Event, source) == 16);
    static_assert(std::is_trivially_copyable_v<ActorId>);
    static_assert(QB_LOCKFREE_EVENT_BUCKET_BYTES >= 2 * header_bytes, "a bucket must hold the header and leave a 16-byte-aligned tail");

    /// What `Event::bucket_size` says of `buckets`: never a part of a width it cannot hold.
    [[nodiscard]] static constexpr std::uint16_t
    width_field(std::size_t const buckets) noexcept {
        return buckets <= std::numeric_limits<std::uint16_t>::max() ? static_cast<std::uint16_t>(buckets) : std::uint16_t{0};
    }
    /// The width of an event, whatever it is. One wider than 65 535 buckets must be where a pipe put it, or behind a copy of
    /// its segment's header: the width is read there. An event built outside a pipe never is so wide (`event_fits_ring`).
    [[nodiscard]] static std::size_t
    buckets(Event const &event) noexcept {
        using pipe = allocator::segmented_pipe<EventBucket>;
        static_assert(pipe::segment_capacity <= std::numeric_limits<std::uint16_t>::max(),
                      "an event wider than its header can say must have a segment to itself");
        if (likely(event.bucket_size != 0))
            return event.bucket_size;
        return pipe::dedicated_width(reinterpret_cast<EventBucket const *>(&event));
    }

#if defined(QB_EVENT_WIRE_SSE2)
    static inline __m128i
    alive_mask() noexcept { // lane 0 = the liveness bit
        return _mm_set_epi32(0, 0, 0, static_cast<int>(alive_bit));
    }
#elif defined(QB_EVENT_WIRE_NEON)
    static inline uint32x4_t
    alive_mask() noexcept {
        return vsetq_lane_u32(alive_bit, vdupq_n_u32(0), 0);
    }
#endif

#if defined(QB_EVENT_WIRE_SSE2)
    // MSVC retains the two-iteration loop for the default bucket. Spell out those
    // constant offsets; other configured bucket sizes keep their exact tail bound.
    static QB_MSVC_FORCEINLINE void
    copy_bucket_tail(unsigned char *d, unsigned char const *s) noexcept {
        if constexpr (QB_LOCKFREE_EVENT_BUCKET_BYTES == 64) {
            _mm_storeu_si128(reinterpret_cast<__m128i *>(d + 32), _mm_loadu_si128(reinterpret_cast<__m128i const *>(s + 32)));
            _mm_storeu_si128(reinterpret_cast<__m128i *>(d + 48), _mm_loadu_si128(reinterpret_cast<__m128i const *>(s + 48)));
        } else {
            for (std::size_t off = 32; off < QB_LOCKFREE_EVENT_BUCKET_BYTES; off += 16)
                _mm_storeu_si128(reinterpret_cast<__m128i *>(d + off), _mm_loadu_si128(reinterpret_cast<__m128i const *>(s + off)));
        }
    }
#endif

    // An unchanged transport bucket. Keep source and the first payload word separate:
    // a handler or constructor may have just written either one independently.
    static inline void
    copy_transport_bucket(void *output, Event const &event) noexcept {
        auto *const       d = static_cast<unsigned char *>(output);
        auto const *const s = reinterpret_cast<unsigned char const *>(&event);
#if defined(QB_EVENT_WIRE_SSE2)
        _mm_storeu_si128(reinterpret_cast<__m128i *>(d), _mm_loadu_si128(reinterpret_cast<__m128i const *>(s)));
        _mm_storel_epi64(reinterpret_cast<__m128i *>(d + 16), _mm_loadl_epi64(reinterpret_cast<__m128i const *>(s + 16)));
        _mm_storel_epi64(reinterpret_cast<__m128i *>(d + 24), _mm_loadl_epi64(reinterpret_cast<__m128i const *>(s + 24)));
        copy_bucket_tail(d, s);
#else
        std::memcpy(d, s, QB_LOCKFREE_EVENT_BUCKET_BYTES);
#endif
    }

    // Copy the first contiguous run of a reply. The first bucket contains all 24 header
    // bytes. Its source identity load must not overlap the handler's fresh payload stores.
    static inline void
    copy_reply(void *output, Event const &e, std::size_t bytes) noexcept {
        auto         *d = static_cast<unsigned char *>(output);
        auto const   *s = reinterpret_cast<unsigned char const *>(&e);
        std::uint64_t meta;
        std::memcpy(&meta, s, 8);
        meta &= ~static_cast<std::uint64_t>(alive_bit);
        std::memcpy(d, &meta, 8);
        std::memcpy(d + 8, &e.source, 8);
        std::memcpy(d + 16, &e.dest, 8);
#if defined(QB_EVENT_WIRE_SSE2)
        if constexpr (QB_LOCKFREE_EVENT_BUCKET_BYTES >= 64) {
            _mm_storel_epi64(reinterpret_cast<__m128i *>(d + 24), _mm_loadl_epi64(reinterpret_cast<__m128i const *>(s + 24)));
            _mm_storeu_si128(reinterpret_cast<__m128i *>(d + 32), _mm_loadu_si128(reinterpret_cast<__m128i const *>(s + 32)));
            _mm_storeu_si128(reinterpret_cast<__m128i *>(d + 48), _mm_loadu_si128(reinterpret_cast<__m128i const *>(s + 48)));
            if (bytes > 64)
                std::memcpy(d + 64, s + 64, bytes - 64);
        } else {
            std::memcpy(d + 24, s + 24, bytes - 24);
        }
#else
        // One bucket: a constant-size copy the compiler expands inline. `bytes - 24` alone is a library
        // call to memmove on every event of a target without SSE2 -- arm64 takes this path, 40 bytes an event.
        if (likely(bytes == QB_LOCKFREE_EVENT_BUCKET_BYTES))
            std::memcpy(d + 24, s + 24, QB_LOCKFREE_EVENT_BUCKET_BYTES - 24);
        else
            std::memcpy(d + 24, s + 24, bytes - 24);
#endif
    }

    /*!
     * @brief `reply()`'s header: complete `dest` and `source` exchanged, `alive` cleared.
     */
    static inline void
    swap_dest_source(Event &e) noexcept {
#if defined(QB_EVENT_WIRE_SSE2)
        // Two 16-byte stores laid exactly where copy() then loads: [0, 16) = state..id with `alive` cleared and the
        // new dest, [16, 32) = the new source and the first 8 payload bytes rewritten unchanged. Each of the copy's
        // first two loads forwards from ONE store of its own size. Scalar 8-byte stores (and the 4-byte bit-field
        // clear) under those 16-byte loads defeat store-to-load forwarding on x86: every reply() stalled its copy
        // until the stores retired (Huly QB-970, MSVC 19.51). The 16-bit codec's header was one 16-byte
        // store for the same reason. reply() already requires its event to occupy its bucket: copy() reads all of it.
        auto *const   p  = reinterpret_cast<__m128i *>(&e);
        const __m128i c0 = _mm_loadu_si128(p);
        const __m128i c1 = _mm_loadu_si128(p + 1);
        _mm_storeu_si128(p, _mm_unpacklo_epi64(_mm_andnot_si128(alive_mask(), c0), c1));
        _mm_storeu_si128(p + 1, _mm_unpackhi_epi64(c0, c1));
#else
        const ActorId previous = e.dest;
        e.dest                 = e.source;
        e.source               = previous;
        e.state.bits.alive     = 0;
#endif
    }

    /*!
     * @brief `forward()`'s header: complete `dest` replaced, `alive` cleared.
     */
    static inline void
    set_dest(Event &e, ActorId const dest) noexcept {
#if defined(QB_EVENT_WIRE_SSE2)
        // `dest` lies in the copy's first 16-byte chunk: one store of that chunk, `alive` cleared, so the copy that
        // follows forwards from it (see swap_dest_source).
        auto *const p = reinterpret_cast<__m128i *>(&e);
        _mm_storeu_si128(p, _mm_unpacklo_epi64(_mm_andnot_si128(alive_mask(), _mm_loadu_si128(p)),
                                               _mm_loadl_epi64(reinterpret_cast<const __m128i *>(&dest))));
#else
        e.dest             = dest;
        e.state.bits.alive = 0;
#endif
    }

    /*!
     * @brief Copy `bytes` bytes of `src` (a whole number of buckets) to `dst`.
     * @details The first 16-byte chunk carries `alive`, cleared in the copy.
     *          The SIMD paths copy a one-bucket event inline, preserving the full source identity
     *          and payload; a wider event hands its tail to `memcpy`.
     * @return `*dst` as the copied event.
     */
    static inline Event &
    copy(void *const dst, Event const &src, std::size_t const bytes) noexcept {
        auto *const       d = static_cast<unsigned char *>(dst);
        const auto *const s = reinterpret_cast<const unsigned char *>(&src);
#if defined(QB_EVENT_WIRE_SSE2)
        const __m128i h = _mm_loadu_si128(reinterpret_cast<const __m128i *>(s));
        _mm_storeu_si128(reinterpret_cast<__m128i *>(d), _mm_andnot_si128(alive_mask(), h));
        if (likely(bytes == QB_LOCKFREE_EVENT_BUCKET_BYTES)) {
            _mm_storel_epi64(reinterpret_cast<__m128i *>(d + 16), _mm_loadl_epi64(reinterpret_cast<__m128i const *>(s + 16)));
            _mm_storel_epi64(reinterpret_cast<__m128i *>(d + 24), _mm_loadl_epi64(reinterpret_cast<__m128i const *>(s + 24)));
            copy_bucket_tail(d, s);
            return *reinterpret_cast<Event *>(dst);
        }
#elif defined(QB_EVENT_WIRE_NEON)
        const uint32x4_t h = vld1q_u32(reinterpret_cast<const uint32_t *>(s));
        vst1q_u32(reinterpret_cast<uint32_t *>(d), vbicq_u32(h, alive_mask()));
        if (likely(bytes == QB_LOCKFREE_EVENT_BUCKET_BYTES)) {
            for (std::size_t off = header_bytes; off < QB_LOCKFREE_EVENT_BUCKET_BYTES; off += 16)
                vst1q_u32(reinterpret_cast<uint32_t *>(d + off), vld1q_u32(reinterpret_cast<const uint32_t *>(s + off)));
            return *reinterpret_cast<Event *>(dst);
        }
#else
        uint64_t lo, hi;
        std::memcpy(&lo, s, sizeof lo);
        std::memcpy(&hi, s + 8, sizeof hi);
        lo &= ~static_cast<uint64_t>(alive_bit);
        std::memcpy(d, &lo, sizeof lo);
        std::memcpy(d + 8, &hi, sizeof hi);
#endif
        std::memcpy(d + header_bytes, s + header_bytes, bytes - header_bytes);
        return *reinterpret_cast<Event *>(dst);
    }

    /*!
     * @brief `copy()` of an event, whatever its width (`buckets` says where it must be), to the tail of `to`.
     */
    static inline Event &
    copy_back(allocator::segmented_pipe<EventBucket> &to, Event const &src) {
        const std::size_t  width = buckets(src);
        EventBucket *const raw   = to.allocate_back(width);
        Event             &event = copy(raw, src, QB_LOCKFREE_EVENT_BUCKET_BYTES); // its first bucket, then the others
        if (unlikely(width != 1))
            std::memcpy(raw + 1, reinterpret_cast<EventBucket const *>(&src) + 1, (width - 1) * QB_LOCKFREE_EVENT_BUCKET_BYTES);
        return event;
    }
};
} // namespace detail

/*!
 * @struct KillEvent
 * @ingroup EventCore
 * @brief Event used to terminate an actor
 */
struct KillEvent : public Event {};

/*!
 * @struct UnregisterCallbackEvent
 * @ingroup EventCore
 * @brief Event used to unregister an actor's callback
 */
struct UnregisterCallbackEvent : public Event {};

/*!
 * @struct CorrelatedEvent
 * @ingroup EventCore
 * @brief Base for any event that carries a `correlation_id` resolving a pending coroutine
 *        continuation (an `ask` reply, a stream chunk, a discovery reply, …).
 * @details The per-core continuation registry routes a reply to the awaiting coroutine by its
 *          `correlation_id`. Because every correlated reply derives from `CorrelatedEvent` as its
 *          first base, the activation gate can read `correlation_id` at a single fixed offset (no
 *          RTTI) and deliver the reply to an actor that is still *Activating* — so the **whole**
 *          coroutine pattern library (`ask`/`ask_stream`/`ping`/`require`/…) works inside `onInit()`.
 *          `0` means "not correlated" (legacy / fire-and-forget).
 */
struct CorrelatedEvent : public Event {
    std::uint64_t correlation_id{0};
};

/*!
 * @struct SignalEvent
 * @ingroup EventCore
 * @brief Event used to handle system signals
 */
struct SignalEvent : public Event {
    int signum;
};

/*!
 * @struct PingEvent
 * @ingroup EventCore
 * @brief Event used for actor health checks / discovery.
 * @details `type` is the discovery target type id; the special value `0` is a **wildcard**
 *          (any live actor replies — used by the targeted liveness `qb::ping`). The inherited
 *          `correlation_id` (0 = none) is echoed back in the `RequireEvent` reply so the coroutine
 *          `qb::ping` / `qb::require` helpers can match it; the legacy broadcast `require<...>()`
 *          leaves it 0. Deriving `CorrelatedEvent` keeps the id at the uniform base offset.
 */
struct PingEvent : public CorrelatedEvent {
    const uint32_t type;

    explicit PingEvent(uint32_t const actor_type) noexcept
        : type(actor_type) {}
    PingEvent(uint32_t const actor_type, uint64_t const corr) noexcept
        : type(actor_type) {
        correlation_id = corr; // inherited from CorrelatedEvent
    }
};

/*!
 * @struct RequireEvent
 * @ingroup EventCore
 * @brief Discovery reply to a `PingEvent` — a live actor of `type` announces itself to the asker.
 * @details Presence IS the status (a dead actor never replies), so there is no `status` field; the
 *          `correlation_id` (from `CorrelatedEvent`) matches it to a pending `co_await qb::require` /
 *          `qb::ping`.
 */
struct RequireEvent : public CorrelatedEvent {
    const uint32_t type;

    explicit RequireEvent(uint32_t const actor_type) noexcept
        : type(actor_type) {}
    RequireEvent(uint32_t const actor_type, uint64_t const corr) noexcept
        : type(actor_type) {
        correlation_id = corr; // inherited from CorrelatedEvent
    }
};

/*!
 * @struct WithData
 * @ingroup EventCore
 * @brief Event template that includes data payload
 * @tparam _Args Types of arguments for the data tuple.
 */
template <typename... _Args>
struct WithData : public Event {
    std::tuple<_Args...> data;

    explicit WithData(_Args &&...args)
        : data(std::forward<_Args>(args)...) {}
};

/*!
 * @struct WithoutData
 * @ingroup EventCore
 * @brief Event template without data payload
 * @tparam _Args Placeholder for template consistency, not used for data.
 */
template <typename... _Args>
class WithoutData : public Event {};

/*!
 * @struct AskData
 * @ingroup EventCore
 * @brief Event template for requesting data, typically without carrying data itself.
 * @tparam _Args Placeholder for template consistency, not used for data.
 */
template <typename... _Args>
struct AskData : public WithoutData<_Args...> {};

/*!
 * @struct FillEvent
 * @ingroup EventCore
 * @brief Event template for events that carry and "fill" data.
 * @tparam _Args Types of arguments for the data tuple.
 */
template <typename... _Args>
struct FillEvent : public WithData<_Args...> {
    using base_t = WithData<_Args...>;
    FillEvent()  = default;
    explicit FillEvent(_Args &&...args)
        : base_t(std::forward<_Args>(args)...) {}
};

/**
 * @typedef VirtualPipe
 * @brief Pipe for event transmission in the actor system
 * @details
 * The outbound event queue of a `VirtualCore`: one per destination core, plus the self-core
 * pair. An `allocator::segmented_pipe` of `EventBucket`s — it grows by linking a 256 KB
 * segment, never copies or compacts what it holds, hands consumed segments back to the core's
 * `segment_pool` (which carves them eight to a 2 MB slab drawn from the process-wide
 * `allocator::slab_cache`, huge-page-backed and prefaulted where the kernel can), and keeps
 * every queued event at the address it was constructed at until the segment holding it is
 * consumed. That last property is what makes the reference
 * `Actor::push()` / `Pipe::push()` return stable for the rest of the handler that obtained it.
 * The same-thread-only contract of the underlying type is met by construction: a `VirtualCore`
 * touches only its own pipes, and the cross-core hop is the mailbox ring, which copies out of
 * them.
 * @ingroup EventCore
 */
using VirtualPipe = allocator::segmented_pipe<EventBucket>;

/**
 * @typedef event
 * @brief Alias for the base Event class
 * @details
 * Provided for naming consistency with other lowercase aliases
 * in the framework.
 * @ingroup EventCore
 */
using event = Event;

/**
 * @typedef service_event
 * @brief Alias for the ServiceEvent class
 * @details
 * Provided for naming consistency with other lowercase aliases
 * in the framework.
 * @ingroup EventCore
 */
using service_event = ServiceEvent;

} // namespace qb

// ============================================================================================
// Concepts over the event hierarchy declared above.
//
// `service_event_type` lived in Actor.h through 2.6.0. It moved here in 3.0 because Pipe.h
// needs it: Pipe's template bodies now sit at the tail of Pipe.h (they shipped as Pipe.tpp),
// and Actor.h included Pipe.h 91 lines above the concept (the 3.0.0 CHANGELOG links both).
// It cannot be reached from there. Event.h is where it belongs anyway: the concept
// constrains `ServiceEvent`, which is declared above, and it needs nothing from
// `qb::Actor`. Every consumer keeps seeing it, since Actor.h includes this header.
//
// `event_qos0_type` deliberately stays at Actor.h:260-261. Only VirtualCore's bodies use it, and
// they sit in VirtualCore.h, which has a complete Actor.h. Moving it too would be churn.
//
// During the template-body migration, this declaration was appended after the closing brace
// above rather than inserted into the existing namespace block, preserving the earlier
// declarations' positions and the citations that referred to them.
// ============================================================================================
#include <type_traits>

namespace qb {

/**
 * @brief Concept for service event types (forwardable events)
 * @ingroup Concepts
 * @tparam T Type to check
 */
template <typename T>
concept service_event_type = std::is_base_of_v<ServiceEvent, T>;

namespace detail {

// ============================================================================================
// ROUTING-FIELD SHADOW GUARD.
//
// `qb::Event` carries its routing header in PRIVATE members -- `state`, `bucket_size`, `id`,
// `dest`, `source` -- and `ServiceEvent` adds two PUBLIC ones, `forward` and
// `service_event_id`. The three sites that stamp that header
// (`VirtualCore::fill_event`, `Pipe::push`, `Pipe::allocated_push`) do it through a value of
// the *derived* type `T`, e.g. `data.id = ...`. So a user event that declares its own member
// of the same name HIDES the base one: the write lands in the user's field, the routing header
// stays as `prepare_event_storage` left it, and the router drops every instance.
//
// MEASURED, not inferred (`struct Row : qb::Event { int id; }`, ten pushes to a live registered
// target): zero `Row`s delivered, a `Drain` pushed AFTER them delivered normally, and no
// diagnostic of any kind -- `-Wall -Wextra -Wpedantic -Wshadow-all -Wshadow-field` say nothing,
// because `-Wshadow-field` does not fire on a base field the derived class cannot see.
//
// WHY ACCESSIBILITY IS THE WHOLE TEST for the five `Event` fields, with no `friend` needed.
// They are private, so for ANY `T` deriving from `qb::Event`, `&T::id` is well-formed in this
// (non-friend) namespace if and only if `T` -- or an intermediate base -- declares its own
// ACCESSIBLE `id`. And an accessible shadow is exactly the silent case: measured, a `private`
// or `protected` shadow is ALREADY rejected loudly, because `fill_event` is a friend of
// `qb::Event` but not of `T`, so `data.id` there is an access error
// (`'id' is a private member of 'Row'`). Public shadows of all five compile clean today --
// including `std::string id`, which swallows the narrowed `EventId` via `operator=(char)`.
//
// `ServiceEvent::forward` / `service_event_id` are PUBLIC, so accessibility says nothing about
// them; those two use type identity against the base's own pointer-to-member type instead,
// which is why they are checked separately and only for service events.
//
// PORTABILITY, measured rather than assumed -- the whole guard rests on access checking being
// part of a `requires`-expression's satisfaction rather than a hard error, which is a place
// compilers have historically differed. Verified on Apple clang 21.0.0 and GNU g++ 16.1.0, in
// BOTH -std=c++20 and -std=c++23, over all seven names and every legitimate shape. MSVC is NOT
// verified here and this workstation cannot verify it; `dev/agent/verify-windows.ps1` is where
// that axis gets checked, and the failure mode to look for is the opposite of a false negative
// -- a compiler that made `&T::id` a hard error instead of an unsatisfied requirement would
// reject every clean event, which the positive controls in the negative-control battery catch
// immediately.
//
// This is deliberately a hard error, never a runtime warning: the defect's entire character is
// that it is silent, and a warning nobody reads reproduces it. It is also deliberately not a
// constraint on `event_type` -- a failed constraint reports "no matching function", which names
// neither the field nor the reason.
// ============================================================================================

/**
 * @brief `true` when `T` declares its own accessible member hiding the named `qb::Event` field.
 * @details Named rather than spelled inline in the `static_assert`s below so the guard is
 *          *testable in both polarities* -- see `qb-core-test-unit-event-field-shadow`. A
 *          `requires` buried in an assertion can only ever be observed failing.
 * @{
 */
template <typename T>
inline constexpr bool hides_event_id = requires { &T::id; };
template <typename T>
inline constexpr bool hides_event_dest = requires { &T::dest; };
template <typename T>
inline constexpr bool hides_event_source = requires { &T::source; };
template <typename T>
inline constexpr bool hides_event_bucket_size = requires { &T::bucket_size; };
template <typename T>
inline constexpr bool hides_event_state = requires { &T::state; };
/** @} */

/**
 * @brief The same, for `ServiceEvent`'s two PUBLIC fields.
 * @details Constrained to service events: `decltype(&T::forward)` is ill-formed for anything
 *          else, and a variable template's initialiser is instantiated whole -- a `&&` against
 *          `service_event_type<T>` would NOT short-circuit it away. Accessibility says nothing
 *          here (both fields are public), so these compare pointer-to-member TYPE identity: a
 *          redeclaration yields `X T::*` where the inherited field yields `Y ServiceEvent::*`.
 * @{
 */
template <service_event_type T>
inline constexpr bool hides_service_forward = !std::is_same_v<decltype(&T::forward), decltype(&ServiceEvent::forward)>;
template <service_event_type T>
inline constexpr bool hides_service_event_id = !std::is_same_v<decltype(&T::service_event_id), decltype(&ServiceEvent::service_event_id)>;
/** @} */

/**
 * @brief Widest event the cross-core mailbox ring can ever accept, in buckets: the ceiling every
 *        enqueue sink owes (Huly QB-61).
 * @details The single source of truth. `SharedCoreCommunication::MaxRingEvents` sizes every
 *          per-producer SPSC ring from it and `VirtualCore::kMaxDeliverableBuckets` is it by
 *          another name; an event wider than this is not backpressured but permanently
 *          unsendable to another core -- `spsc::enqueue<_All = true>` is all-or-nothing -- so the
 *          flush DROPS it with a `QB_LOG_CRIT` (VirtualCore.cpp, `__flush_pipes__`). With the
 *          default 64-byte bucket that is 1023 buckets, ~64 KiB.
 */
inline constexpr std::size_t max_deliverable_buckets = (std::numeric_limits<uint16_t>::max)() / QB_LOCKFREE_EVENT_BUCKET_BYTES;

/**
 * @brief `true` when a `T` constructed by value fits the cross-core mailbox ring.
 * @details `sizeof(T)` is known at compile time and so is the ceiling, which is why the static
 *          half of the width contract is a compile-time error rather than the runtime drop that
 *          used to be its only report (Huly QB-61). The trailing bytes of an `allocated_push`
 *          are a runtime quantity and keep the runtime check. Named rather than spelled inline
 *          in the `static_assert` so the guard is *testable in both polarities* -- see
 *          `qb-core-test-unit-event-field-shadow`.
 */
template <typename T>
inline constexpr bool event_fits_ring = allocator::getItemSize<T, EventBucket>() <= max_deliverable_buckets;

/**
 * @brief `true` when `T` asks for no more alignment than the event queues give: an `EventBucket`'s
 *        (Huly QB-269).
 * @details Every queue an event crosses -- the pipe segments, the mailbox rings, the receive buffer,
 *          the activation stash -- holds `EventBucket`s and advances in whole buckets, so an event
 *          starts on a bucket boundary and nothing stronger: a segment's first event already sits one
 *          bucket past a header, and two events of two buckets each, one bucket apart, cannot both be
 *          aligned to two. `qb::Event` itself is aligned to exactly one bucket, which every event
 *          inherits; an `alignas` past it was accepted and constructed at an address its alignment
 *          forbids (UBSan: "store to misaligned address ... which requires 128 byte alignment", at
 *          every sink). Named rather than spelled inline in the `static_assert` so the guard is
 *          *testable in both polarities* -- see `qb-core-test-unit-event-field-shadow`.
 */
template <typename T>
inline constexpr bool event_fits_bucket_alignment = alignof(T) <= alignof(EventBucket);

/**
 * @brief Type id for `T`, refusing to route an event that hides a `qb::Event` routing field -- or one
 *        the queues cannot carry: wider than the mailbox ring, aligned past a bucket, a QoS-0 payload
 *        that is not trivially destructible.
 * @tparam T The event type being constructed and routed.
 * @return `Event::type_to_id<T>()` -- identical value, identical cost (the checks are
 *         compile-time only and this compiles to the same load as the call it replaced).
 * @details Called from the three -- and, measured, only three -- sites that stamp the routing
 *          header on a derived-typed value: `VirtualCore::fill_event` (VirtualCore.h:1329-1332) and
 *          `Pipe::push` / `Pipe::allocated_push` in Pipe.h. The two `Pipe` bodies do
 *          NOT call `fill_event`; they duplicate it, so a guard placed only in `fill_event`
 *          would miss `Actor::to(dest).push<E>()` and `allocated_push<E>()` entirely.
 *          Everything else that constructs a user event -- `Actor::push`/`send`/`broadcast`/
 *          `build_event`, `Actor::EventBuilder::push`, `CoroContext::push`/`push_to`/
 *          `broadcast`, `qb::ask`/`ask_stream`/`yield_answer`/`PubSub::publish` -- funnels
 *          into one of those three.
 */
template <typename T>
[[nodiscard]] inline EventId
routing_safe_type_id() noexcept {
    static_assert(!hides_event_id<T>, "qb: this event type declares its own member named 'id', which HIDES the private routing field "
                                      "qb::Event::id. The framework would write the event's type id into YOUR member and leave the "
                                      "routing header unset, so every instance would be constructed, pushed and SILENTLY NEVER "
                                      "DELIVERED. Rename your member (e.g. 'id' -> 'row_id'). The offending type is the template "
                                      "argument of the qb::detail::routing_safe_type_id<T> instantiation named below.");
    static_assert(!hides_event_dest<T>, "qb: this event type declares its own member named 'dest', which HIDES the private routing field "
                                        "qb::Event::dest. The framework would write the destination into YOUR member and leave the "
                                        "routing header unset, so every instance would be constructed, pushed and SILENTLY NEVER "
                                        "DELIVERED. Rename your member (e.g. 'dest' -> 'target'). The offending type is the template "
                                        "argument of the qb::detail::routing_safe_type_id<T> instantiation named below.");
    static_assert(!hides_event_source<T>, "qb: this event type declares its own member named 'source', which HIDES the private routing field "
                                          "qb::Event::source. The framework would write the sender id into YOUR member and leave the "
                                          "routing header unset, so getSource()/reply() would be wrong and the event may be SILENTLY NEVER "
                                          "DELIVERED. Rename your member (e.g. 'source' -> 'origin'). The offending type is the template "
                                          "argument of the qb::detail::routing_safe_type_id<T> instantiation named below.");
    static_assert(!hides_event_bucket_size<T>,
                  "qb: this event type declares its own member named 'bucket_size', which HIDES the private routing "
                  "field qb::Event::bucket_size. The framework would write the event's pipe footprint into YOUR "
                  "member and leave the header's size at zero, corrupting the pipe walk. Rename your member "
                  "(e.g. 'bucket_size' -> 'chunk_size'). The offending type is the template argument of the "
                  "qb::detail::routing_safe_type_id<T> instantiation named below.");
    static_assert(!hides_event_state<T>, "qb: this event type declares its own member named 'state', which HIDES the private routing field "
                                         "qb::Event::state -- the header word carrying the alive bit, the QoS and the bucket factor. "
                                         "Rename your member (e.g. 'state' -> 'status'). The offending type is the template argument of "
                                         "the qb::detail::routing_safe_type_id<T> instantiation named below.");

    if constexpr (service_event_type<T>) {
        static_assert(!hides_service_forward<T>, "qb: this service event type declares its own member named 'forward', which HIDES "
                                                 "qb::ServiceEvent::forward. The framework would write the return path into YOUR member, so "
                                                 "received() would swap the wrong field and the reply would not come back. Rename your member. "
                                                 "The offending type is the template argument of the qb::detail::routing_safe_type_id<T> "
                                                 "instantiation named below.");
        static_assert(!hides_service_event_id<T>, "qb: this service event type declares its own member named 'service_event_id', which HIDES "
                                                  "qb::ServiceEvent::service_event_id. The framework would swap the wrong field and the event "
                                                  "would be routed under the wrong type id. Rename your member. The offending type is the "
                                                  "template argument of the qb::detail::routing_safe_type_id<T> instantiation named below.");
    }

    // The OTHER contract every enqueue sink owes, and the one that used to be checked at only
    // one of the three. `VirtualCore::fill_event` has carried this assertion since 2.x
    // (VirtualCore.h:1334-1337), so `Actor::push` and `Actor::send` were guarded; `Pipe::push` and
    // `Pipe::allocated_push` duplicate `fill_event` rather than calling it, so
    // `getPipe(dest).push<E>()` and `.allocated_push<E>()` were not -- exactly the gap the
    // routing-field guard above was written to close for the header fields. MEASURED on this
    // tree before the fix: 20000 `EventQOS0` events carrying a heap payload, enqueued with
    // `getPipe(dest).push<E>()` at a core too busy to drain them, ended the run with 18977 live
    // payloads. That is not a bookkeeping nicety -- it is an unbounded leak on a path a program
    // reaches by being under load.
    //
    // WHY ONLY EventQOS0. QoS is a binary backpressure policy, not a priority. A `qos == 0`
    // event is the one thing the cross-core flush is allowed to DISCARD when a peer's mailbox is
    // full, and it discards it WITHOUT disposing it -- `__refused__` answers `settled` for
    // `if (!event.state.bits.qos)`, with no `_router.dispose()` (VirtualCore.cpp:2285-2299). Every other event is
    // retried, or destroyed if that core has stopped, and an event that is DELIVERED has its destructor run once by
    // the receiving core whichever primitive queued it -- which is why a plain `qb::Event`
    // subclass owning heap is legitimate here and is deliberately NOT rejected. See
    // `qb/tests/core/system/messaging/send-nontrivial-payload.cpp`, which pins that to a zero
    // live-object balance on every placement path.
    // The width contract: a value of `T` must fit the cross-core mailbox ring, or the flush can
    // only ever drop it. The runtime drop stays for the trailing bytes of an `allocated_push`;
    // the part `sizeof` decides is decided here, at the one funnel every enqueue sink reaches.
    static_assert(event_fits_ring<T>, "qb: this event type is WIDER than the cross-core mailbox ring (sizeof(T) exceeds "
                                      "qb::detail::max_deliverable_buckets buckets, ~64 KiB with the default 64-byte bucket), so no "
                                      "instance of it could ever be delivered to another core: the flush would dispose it and log a "
                                      "QB_LOG_CRIT, and the message would be lost. Keep the event small and move the bulk behind a "
                                      "pointer member (a std::shared_ptr<std::vector<T>> held by the receiver, see "
                                      "Pipe::allocated_push). The offending type is the template argument of the "
                                      "qb::detail::routing_safe_type_id<T> instantiation named below.");
    // The alignment contract (Huly QB-269): the queues place an event on a bucket boundary and
    // nothing stronger, so a type that asks for more would be constructed misaligned.
    static_assert(event_fits_bucket_alignment<T>,
                  "qb: this event type is aligned PAST qb::EventBucket (alignof(T) > alignof(EventBucket), the cache-line "
                  "size, 64 bytes by default). Every queue an event crosses -- the pipe, the mailbox ring, the activation "
                  "stash -- places it on a bucket boundary and nothing stronger, so an instance would be constructed at an "
                  "address its alignment forbids. Drop the alignas from the event (and from any member it holds by value), "
                  "or keep the over-aligned data behind a pointer member. The offending type is the template argument of "
                  "the qb::detail::routing_safe_type_id<T> instantiation named below.");

    if constexpr (std::is_base_of_v<EventQOS0, T>) {
        static_assert(std::is_trivially_destructible_v<T>,
                      "qb: this event derives from qb::EventQOS0 but is NOT trivially destructible. A QoS-0 event is the "
                      "one kind the cross-core flush may DROP on backpressure, and it drops it without running its "
                      "destructor -- so a std::string / std::vector / smart-pointer member LEAKS, silently and without "
                      "bound, exactly when the system is busiest. Either give the event a trivially destructible payload "
                      "(qb::string<N>, PODs, or bulk data behind a shared_ptr held by the RECEIVER), or derive from "
                      "qb::Event instead: a plain event is retried rather than dropped, and is disposed exactly once. The "
                      "offending type is the template argument of the qb::detail::routing_safe_type_id<T> instantiation "
                      "named below.");
    }

    return Event::type_to_id<T>();
}

} // namespace detail

} // namespace qb

#endif // QB_EVENT_H
