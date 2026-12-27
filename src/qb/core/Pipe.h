/**
 * @file qb/core/Pipe.h
 * @brief Low-level actor communication channel for the QB Actor Framework.
 *
 * Defines `qb::Pipe`, the direct communication channel between two actors.
 * A `Pipe` object is typically obtained via `Actor::getPipe(dest)` and provides
 * fine-grained control over event sending — including support for pre-sized
 * buffer allocation for large payloads.
 *
 * ### When to use `Pipe` directly
 * - Sending **multiple events** to the same destination in one logical operation:
 *   the pipe lookup (hash-map access) is done once, then all events are pushed
 *   through the same channel.
 * - Sending events with a variable-length tail.
 *   `allocated_push()` reserves the requested number of raw bytes immediately
 *   after the event object.
 * - Low-level integration where the caller needs direct buffer access.
 *
 * For the common case of sending a single event, prefer `Actor::push<E>(dest, ...)`
 * or the fluent `Actor::to(dest).push<E>(...)` interface.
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

#ifndef QB_PROXYPIPE_H
#define QB_PROXYPIPE_H
#include "ActorId.h"
#include "Event.h"

namespace qb {

/*!
 * @class Pipe
 * @ingroup PipeCore
 * @brief Low-level, typed communication channel between two actors.
 *
 * @details
 * A `Pipe` is the underlying object that routes events from a source actor
 * to a destination actor. It wraps a `VirtualPipe` (the source `VirtualCore`'s
 * segmented outbound queue towards the destination core) together with the
 * identity of both endpoints.
 *
 * Instances are obtained via `Actor::getPipe(dest)`. Holding a `Pipe` object
 * avoids repeated map lookups when sending several events to the same destination
 * within a single event handler or callback.
 *
 * ### Example — bulk send via Pipe
 * @code
 * // Inside an actor event handler
 * qb::Pipe channel = getPipe(worker_id);
 *
 * channel.push<StartEvent>();
 * channel.push<DataEvent>(buffer, length);
 * channel.push<DoneEvent>(status_code);
 * @endcode
 *
 * ### Example — large payload with `allocated_push`
 * @code
 * // 1 MB of bulk data, kept on the heap so the event stays small.
 * auto large_vec = std::make_shared<std::vector<char>>(1024 * 1024);
 * // ... fill large_vec ...
 *
 * qb::Pipe pipe = getPipe(processor_id);
 * // `size` is the TRAILING bytes reserved AFTER the event, not the total footprint:
 * // allocated_push adds sizeof(LargeDataEvent) itself. The vector is owned by the
 * // shared_ptr, so the event carries only the pointer — no trailing bytes needed.
 * auto& ev = pipe.allocated_push<LargeDataEvent>(0, large_vec);
 * // ev is fully constructed in the pre-allocated buffer slot.
 * @endcode
 *
 * @note A default-constructed `Pipe` is invalid (its internal pointer is null).
 *       Always initialise a `Pipe` via `Actor::getPipe()`.
 *
 * @see Actor::getPipe
 * @see Actor::to
 * @see Actor::push
 */
class Pipe {
    friend class VirtualCore;
    friend class Actor;

    VirtualPipe *pipe;

    ActorId dest;
    ActorId source;

    /// This thread's table of outbound pipes by logical `CoreId` (`VirtualCore::_pipe_of_core`), bound with the core
    /// by `VirtualCore::__bind_thread__` and null on a thread that runs no core. It is what lets `Actor::getPipe`
    /// resolve a destination inline in `Actor.h`, without naming `VirtualCore`: a call out of line returned the
    /// 24-byte `Pipe` through memory (ActorId64), and an out-of-line accessor of the table cost the push cells half
    /// of what the inline shape gives back (PipePush -13 % against v3.2.1 through a call, -27 % inline; macOS
    /// validation, 2026-10-24). Anchored like `Event::__core_scope__`: one descriptor per thread, not per image.
    QB_ABI_ANCHOR static inline thread_local VirtualPipe *const *__pipe_of_core__ = nullptr;

    Pipe(VirtualPipe &i_pipe, ActorId i_dest, ActorId i_source) noexcept
        : pipe(&i_pipe)
        , dest(i_dest)
        , source(i_source) {}

public:
    Pipe()                        = default;
    Pipe(Pipe const &)            = default;
    Pipe &operator=(Pipe const &) = default;

    /*!
     * @brief Construct and enqueue an event of type `_Event` through this pipe.
     *
     * @tparam _Event  Event type to construct and send (must derive from `qb::Event`).
     * @tparam _Args   Types of constructor arguments forwarded to `_Event`.
     * @param  args    Arguments forwarded to the `_Event` constructor.
     * @return Mutable reference to the newly constructed event in the pipe buffer.
     *         The caller may modify event fields via this reference before the event
     *         is consumed by the destination actor.
     *
     * @attention **The reference stays valid until the handler or callback that obtained it
     *            returns** — and no longer. The pipe is segmented (`qb::VirtualPipe`): a later
     *            `push`/`allocated_push`, including one issued indirectly by
     *            `Actor::push`/`send`/`broadcast` to any actor on the same destination core,
     *            links a new segment when it needs room and never moves or compacts what an
     *            earlier push placed. What ends the reference is the engine consuming the event,
     *            which it only does between handlers: the next `__receive__` pass for a same-core
     *            destination, the next `__flush_all__` for a remote one. Never keep it across a
     *            `co_await` or in a member. Pinned by `SegmentedPipeContract.*` in
     *            `tests/io/unit/core/segmented-pipe.cpp` and, end to end through the engine, by
     *            `PushReferenceStability.*` in `tests/core/system/messaging/push-reference-stability.cpp`.
     *
     * @details
     * Events pushed through `Pipe::push()` are delivered in FIFO order relative to
     * other `push()` calls from the same source to the same destination. This mirrors
     * the ordering guarantees of `Actor::push()`.
     *
     * @note Use `allocated_push()` instead when the event carries raw bytes after the object:
     *       it reserves them with the event, in one contiguous range.
     *
     * @warning **noexcept + allocation.** This method is `noexcept`, yet it grows the
     *          pipe buffer (which may `throw std::bad_alloc` on memory exhaustion) and
     *          constructs the event in place (whose constructor may also throw, e.g. an
     *          event holding a `std::string`/`std::vector` under low memory). Because a
     *          throw cannot escape a `noexcept` function, **any such failure calls
     *          `std::terminate()` and aborts the whole process** — it is not a
     *          recoverable error. This is by design: events are expected to be small,
     *          quasi-POD messages on a system provisioned with enough memory, and an
     *          allocation failure in the messaging hot path is treated as fatal. Keep
     *          event constructors allocation-light (or move heap data in via
     *          already-allocated `shared_ptr`s) if process-abort-on-OOM is unacceptable.
     *          The same contract applies to `allocated_push()`, `Actor::push()`,
     *          `Actor::send()` and `Actor::broadcast()`.
     */
    template <typename _Event, typename... _Args>
    _Event &push(_Args &&...args) const noexcept;

    /*!
     * @brief Construct and enqueue an event with raw bytes reserved right after it.
     *
     * @tparam _Event  Event type to construct and send (must derive from `qb::Event`).
     * @tparam _Args   Types of constructor arguments forwarded to `_Event`.
     * @param  size    **Extra** bytes to reserve *after* the event object — NOT the total
     *                 footprint. The implementation adds `sizeof(_Event)` itself
     *                 and rounds up to whole `QB_LOCKFREE_EVENT_BUCKET_BYTES` buckets; a length
     *                 no memory can hold is fatal, as `push()` says. So pass only the trailing
     *                 payload bytes: `allocated_push<E>(0)` reserves exactly one event, and
     *                 `allocated_push<E>(n)` reserves `ceil((sizeof(E) + n) / bucket)` buckets.
     *                 Passing `sizeof(_Event) + n` counts the event twice and leaves less
     *                 room for the tail in the destination ring. For a payload owned by a
     *                 smart pointer with no inline tail, pass zero.
     * @param  args    Arguments forwarded to the `_Event` constructor.
     * @return Mutable reference to the newly constructed event in the pre-allocated slot.
     *         Valid until the handler or callback that obtained it returns — same contract as `push()`.
     *
     * @details
     * Use this overload instead of `push()` when the event's **effective in-pipe size**
     * exceeds `sizeof(_Event)` — for example when `_Event` owns a `shared_ptr` to a
     * large heap-allocated container that you want the framework to account for during
     * buffer growth decisions.
     *
     * Ordering guarantees are identical to `push()`.
     *
     * ### Example
     * @code
     * // 1 MB binary blob forwarded to a processing actor
     * auto blob = std::make_shared<std::vector<std::byte>>(1024 * 1024);
     * // ... fill blob ...
     *
     * struct BlobEvent : qb::Event {
     *     std::shared_ptr<std::vector<std::byte>> data;
     *     explicit BlobEvent(std::shared_ptr<std::vector<std::byte>> d)
     *         : data(std::move(d)) {}
     * };
     *
     * qb::Pipe pipe = getPipe(processor_id);
     * // `size` is the TRAILING bytes only — sizeof(BlobEvent) is added internally.
     * // Here the blob lives on the heap behind a shared_ptr, so the event's in-pipe
     * // footprint is just the event: no trailing bytes are needed at all.
     * auto& ev = pipe.allocated_push<BlobEvent>(0, blob);
     * @endcode
     *
     * @note `size == 0` is the normal case and reserves exactly the event
     *       (`ceil(sizeof(_Event) / QB_LOCKFREE_EVENT_BUCKET_BYTES)` buckets) — the event
     *       itself is never under-allocated. Only pass a non-zero `size` when you intend to
     *       write raw bytes into the region immediately following the event object, as
     *       `qb-core`'s messaging tests do
     *       (`allocated_push<TestEvent>(32)` + a 32-byte tail).
     *       The exact bucket arithmetic is pinned by
     *       `EventHeader.AllocatedPushRoundingMatchesCeilDivide` in
     *       `tests/core/unit/core/event-header.cpp`.
     *
     * @warning **Maximum event size.** To another core, an event's total in-pipe footprint must not
     *          exceed the per-core mailbox ring capacity, which is
     *          `(std::numeric_limits<uint16_t>::max() / QB_LOCKFREE_EVENT_BUCKET_BYTES)`
     *          buckets — i.e. **~1023 buckets (≈64 KiB with the default 64-byte,
     *          cache-line bucket)**. A larger event cannot be enqueued into another
     *          core's mailbox, so the cross-core flush **drops it**: an `oversize` dead letter,
     *          a `QB_LOG_CRIT` that names the source, destination and bucket count, and the event's
     *          destructor; the next pass goes on with what is queued behind it. Dropping is
     *          deliberate — the event is undeliverable by construction rather than by timing, so
     *          retrying it would hold the whole outbound stream to that core hostage (head-of-line)
     *          and `Main::join()` would never return. For large payloads, put the data on the heap
     *          (e.g. a `std::shared_ptr<std::vector<T>>` member) and keep the event itself
     *          small — do **not** size `allocated_push` to the payload bytes.
     *
     *          On its own core an event is delivered whatever its width. `bucket_size` is a
     *          `uint16_t` and says 0 above 65535 buckets (4 MiB), which `getSize()` then returns:
     *          let such an event carry the length of its payload in a member. The core reads the
     *          width from the segment that an event so wide has to itself (Huly QB-1387).
     *          Pinned by `OversizeEvent.OversizedEventDoesNotWedgeTheEngine` in
     *          `source/core/tests/system/messaging/oversize-event-probe.cpp` and `WideEvent.*` in
     *          `source/core/tests/system/messaging/wide-event.cpp`.
     */
    template <typename _Event, typename... _Args>
    [[nodiscard]] _Event &allocated_push(std::size_t size, _Args &&...args) const noexcept;

    /*!
     * @brief Get the destination actor ID
     * @return ActorId of the destination
     */
    [[nodiscard]] inline ActorId
    getDestination() const noexcept {
        return dest;
    }

    /*!
     * @brief Get the source actor ID
     * @return ActorId of the source
     */
    [[nodiscard]] inline ActorId
    getSource() const noexcept {
        return source;
    }
};

/**
 * @typedef pipe
 * @brief Alias for the Pipe class
 * @details Provided for naming consistency with other lowercase aliases in the framework
 * @ingroup PipeCore
 */
using pipe = Pipe;

} // namespace qb

// ============================================================================================
// Pipe -- TEMPLATE BODIES.  TEMPLATES ONLY BELOW THIS LINE.
//
// Event construction and pushing through the channel: the definitions of `Pipe::push` and
// `Pipe::allocated_push` declared above. They shipped as `core/Pipe.tpp` through 2.6.0 and
// moved here in 3.0 -- `.h` is now the only header extension in qb.
//
// Pipe.tpp had NO includes of its own; it relied entirely on whatever its includer had already
// pulled, which is why it could never have been compiled alone. Standing on its own needs two
// things, and both are handled here rather than at the top of the file:
//   * `<qb/system/event/router.h>` for `router::ensure_disposer`. `router` appears nowhere in
//     Pipe's declarations -- it is a body-only dependency, so the include belongs next to the
//     bodies. router.h pulls nothing from qb/core, so there is no cycle either way.
//   * the `service_event_type` concept, formerly declared in Actor.h after its Pipe.h include.
//     Pipe's bodies could not reach that later declaration while Actor.h was including them.
//     The concept now lives in Event.h, which Pipe.h includes before these template bodies.
// Both are position problems, not file-extension problems -- which is the whole reason a `.tpp`
// was never the fix.
//
// During the template-body migration, the include and bodies were appended after the namespace
// closed, preserving the earlier declarations' positions and the citations referring to them.
//
// TEMPLATES ONLY, and the reason outlives the extension: this header is reached both by
// libqb-core's single amalgamated TU (via Actor.cpp) and by every consumer TU, and the include
// guard stops double inclusion only WITHIN one TU. Every definition below is a template, which
// gives it vague linkage; one non-template, non-`inline` definition added here is an instant
// duplicate symbol between the archive and any consumer object. `inline` is not the workaround
// -- it leaves N definitions of one entity in the program. Anything non-template belongs in a
// .cpp.
// ============================================================================================
#include <qb/system/event/router.h>

namespace qb {

template <typename T, typename... _Args>
T &
Pipe::push(_Args &&...args) const noexcept {
    router::ensure_disposer<Event, T>();
    constexpr std::size_t BUCKET_SIZE = allocator::getItemSize<T, EventBucket>();
    // Raw + prepare + placement-new, not pipe->allocate_back<T>(...) — see
    // detail::prepare_event_storage (Event.h): SharedCoreCommunication::send's self-pointer guard
    // scans this whole bucket range, so the bytes the payload leaves untouched must be zero and
    // not whatever the recycled pipe buffer happened to hold.
    auto *const raw = pipe->allocate_back(BUCKET_SIZE);
    detail::prepare_event_storage(raw, BUCKET_SIZE * sizeof(EventBucket));
    auto &data  = *(new (reinterpret_cast<T *>(raw)) T(std::forward<_Args>(args)...));
    data.id     = detail::routing_safe_type_id<T>(); // == type_to_id<T>(), + the shadow guard
    data.dest   = dest;
    data.source = source;
    // C++20: use service_event_type concept
    if constexpr (service_event_type<T>) {
        data.forward = source;
        std::swap(data.id, data.service_event_id);
    }

    data.bucket_size = detail::event_wire::width_field(BUCKET_SIZE);
    return data;
}

template <typename T, typename... _Args>
T &
Pipe::allocated_push(std::size_t size, _Args &&...args) const noexcept {
    router::ensure_disposer<Event, T>();
    // Each length in buckets, then their sum: the sum of the octets could wrap. More than a segment can count is refused as the
    // memory for it would be.
    static_assert(sizeof(T) % sizeof(EventBucket) == 0, "an event takes whole buckets");
    size = sizeof(T) / sizeof(EventBucket) + size / sizeof(EventBucket) + static_cast<bool>(size % sizeof(EventBucket));
    // The trailing buckets an allocated_push reserves are legitimately uninitialised, and they are
    // inside the range the cross-core guard scans — prepare them too. See
    // detail::prepare_event_storage (Event.h).
    auto *const raw = pipe->allocate_back(size);
    detail::prepare_event_storage(raw, size * sizeof(EventBucket));
    auto &data = *(new (reinterpret_cast<T *>(raw)) T(std::forward<_Args>(args)...));

    data.id     = detail::routing_safe_type_id<T>(); // == type_to_id<T>(), + the shadow guard
    data.dest   = dest;
    data.source = source;
    // C++20: use service_event_type concept
    if constexpr (service_event_type<T>) {
        data.forward = source;
        std::swap(data.id, data.service_event_id);
    }

    data.bucket_size = detail::event_wire::width_field(size);
    return data;
}

} // namespace qb
#endif // QB_PROXYPIPE_H
