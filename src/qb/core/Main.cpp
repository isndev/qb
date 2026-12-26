/**
 * @file qb/core/Main.cpp
 * @brief Implementation of the Main class for the QB Actor Framework
 *
 * This file contains the implementation of the Main class and related components
 * such as CoreInitializer and SharedCoreCommunication which form the foundation
 * of the QB Actor Framework's runtime system.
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

#include <cassert>
#include <chrono>
#include <csignal>
#include <cstring>
#include <iostream>
#include <qb/core/Main.h>
#include <qb/core/VirtualCore.h>
#include <qb/io/async/listener.h>
#include <qb/system/cpu.h>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace qb {

// CoreInitializer
CoreInitializer::CoreInitializer(CoreId const index)
    : _index(index)
    , _ids(index)
    , _affinity{index}
    , _latency{}
    , _idle_spin{kDefaultIdleSpin}
    , _io_poll_interval{kDefaultIoPollInterval} {}

CoreInitializer::~CoreInitializer() noexcept {
    clear();
}

void
CoreInitializer::clear() noexcept {
    _ids.clear_reservations();
    _affinity.clear();
    _actor_factories.clear();
    _registered_services.clear();
}

CoreInitializer::ActorBuilder
CoreInitializer::builder() noexcept {
    return ActorBuilder{*this};
}

CoreInitializer &
CoreInitializer::setAffinity(CoreIdSet const &id) noexcept {
    _affinity          = id;
    _affinity_explicit = true;
    return *this;
}

CoreInitializer &
CoreInitializer::setLatency(qb::duration const latency) noexcept {
    _latency = latency;
    return *this;
}

CoreInitializer &
CoreInitializer::setIdleSpin(qb::duration const idle_spin) noexcept {
    _idle_spin = idle_spin;
    return *this;
}

CoreInitializer &
CoreInitializer::setIoPollInterval(qb::duration const interval) noexcept {
    _io_poll_interval = interval;
    return *this;
}

CoreId
CoreInitializer::getIndex() const noexcept {
    return _index;
}

CoreIdSet const &
CoreInitializer::getAffinity() const noexcept {
    return _affinity;
}

qb::duration
CoreInitializer::getLatency() const noexcept {
    return _latency;
}

qb::duration
CoreInitializer::getIdleSpin() const noexcept {
    return _idle_spin;
}

qb::duration
CoreInitializer::getIoPollInterval() const noexcept {
    return _io_poll_interval;
}

CoreInitializer &
CoreInitializer::setDeadLetterHandler(DeadLetterHandler handler) noexcept {
    _dead_letter_handler = std::move(handler); // a move: the copy, if any, was the caller's
    return *this;
}

CoreInitializer &
CoreInitializer::setPassTiming(bool const enabled) noexcept {
    _pass_timing = enabled;
    return *this;
}

bool
CoreInitializer::getPassTiming() const noexcept {
    return _pass_timing;
}

// !CoreInitializer

// CoreInitializer::ActorBuilder

CoreInitializer::ActorBuilder::ActorBuilder(CoreInitializer &initializer) noexcept
    : _initializer(initializer)
    , _valid(true) {}

bool
CoreInitializer::ActorBuilder::valid() const noexcept {
    return _valid;
}
CoreInitializer::ActorBuilder::
operator bool() const noexcept {
    return valid();
}
CoreInitializer::ActorBuilder::ActorIdList
CoreInitializer::ActorBuilder::idList() const {
    return _ret_ids;
}
// !CoreInitializer::ActorBuilder

static auto
set_from_core_initializers(CoreInitializerMap const &core_initializers) {
    CoreIdSet core_ids;
    for (const auto &index : core_initializers | std::views::keys)
        core_ids.insert(index);
    return core_ids;
}

// SharedCoreCommunication
SharedCoreCommunication::SharedCoreCommunication(CoreInitializerMap const &core_initializers)
    : _core_set(set_from_core_initializers(core_initializers))
    , _mail_boxes(_core_set.getSize())
    , _core_stopped(_core_set.getSize()) {
    for (auto &flag : _core_stopped)
        flag.store(false, std::memory_order_relaxed); // no core has stopped yet
    // In the initializer map's order, as until 3.3 -- the heap's placement of the mailboxes is the one the engine measured
    // with. Their blocks go back to the region cache in the exact reverse (`release_mailboxes`, from
    // `Main::release_shared_com`).
    for (const auto &[index, initializer] : core_initializers) {
        const auto nb_producers               = _core_set.getNbCore();
        _mail_boxes[_core_set.resolve(index)] = std::make_unique<Mailbox>(nb_producers, initializer.getLatency(), initializer.getIdleSpin());
    }
    _drain = std::make_unique_for_overwrite<EventBucket[]>(MaxRingEvents);
    // The death watch's bits, zeroed, after the mailboxes (see the member). Made before any core thread exists and freed
    // after every one has joined, never moved: the Dekker pair in `__watch__` / `__announce_stop__` reads the same
    // atomics it always did, only from another address.
    _watched_by = std::make_unique<std::atomic<std::uint64_t>[]>(_core_set.getNbCore() * ((_core_set.getNbCore() + 63) / 64));
}

void
SharedCoreCommunication::release_mailboxes(std::span<CoreId const> const built_order) noexcept {
    // The mailboxes go back to the region cache in the REVERSE of the order they were built in (Huly QB-203). The cache
    // lends the region of a size it took back last, first: released last, the first mailbox built has its block back
    // first in the next engine of this shape, which builds the same core's mailbox first, and so on -- each core's
    // mailbox in the block its predecessor wrote, its rings where they were (mpsc.h). Released in the order they were
    // built, as the vector's destructor happened to, each next mailbox took another core's block, whose ring for its
    // own core had been that core's own index and never written: the next engine faulted a ring per mailbox on its
    // first lap (248 pages for a second 16-core engine whose pairs all lap their rings, 25 given back in reverse).
    for (auto index = built_order.rbegin(); index != built_order.rend(); ++index)
        _mail_boxes[_core_set.resolve(*index)].reset();
}

SharedCoreCommunication::~SharedCoreCommunication() noexcept {
    // Those `release_mailboxes` has not given back, in reverse resolved order: explicit, since a vector's destructor
    // does not specify the order in which it destroys its elements.
    for (auto mailbox = _mail_boxes.rbegin(); mailbox != _mail_boxes.rend(); ++mailbox)
        mailbox->reset();
}

#ifndef NDEBUG
namespace {
/**
 * @brief Debug guard: refuse to relocate an event that points into its own storage.
 * @details
 * Cross-core delivery moves an event by raw `memcpy` — sender pipe → destination mailbox ring →
 * receive buffer — and never runs the source destructor. That is sound only for a **trivially
 * relocatable** payload: one holding no pointer into itself. A member that does (a cursor into an
 * inline array, or a **short `std::string` on libstdc++**, whose `_M_p` addresses its own
 * `_M_local_buf`) still points at the *sender's* pipe once the bytes land elsewhere, so the
 * handler reads reused memory and the receiver's destructor frees an address that never came from
 * the heap.
 *
 * There is no way to catch this at compile time: C++20 has no `is_trivially_relocatable`, clang's
 * builtin also rejects `std::vector` (which is perfectly safe here), and without reflection a
 * `static_assert` cannot inspect an event's members. So the check is done on the value, at the one
 * moment it matters, and only in debug builds.
 *
 * Crucially this restores visibility on the development platform: libc++ recomputes a short
 * string's `data()` from `this`, so macOS could never observe the corruption — only Linux could,
 * and only in production. This guard fires on both.
 *
 * Scans the exact byte range that is about to be copied (`bucket_size` buckets, which covers the
 * event plus any `allocated_push` tail) for a pointer-sized word addressing that same range.
 * Words are read through `memcpy` into an integer, so no pointer is formed from padding.
 *
 * @warning This is only sound because every event-construction site prepares the bucket range
 *          first — `qb::detail::prepare_event_storage`, called by `Pipe::push`,
 *          `Pipe::allocated_push`, `VirtualCore::push<T>` and `VirtualCore::send<T>`. An event's
 *          range is NOT fully written by its payload (dead bytes inside `sizeof(T)`, such as the
 *          tail of a heap-backed `std::string`'s SSO buffer on libstdc++; tail padding; the
 *          `allocated_push` tail), and those bytes come out of a reused, heap-recycled pipe
 *          buffer. Without the prepare step a stale value that happens to address the range makes
 *          this fire on a perfectly relocatable payload — measured at 2/30 on
 *          `qb-core-test-system-shutdown-saturation` (Linux, libstdc++), with the offending word
 *          at offsets 40 and 56 of a 64-byte event whose live members end at 52. Do not remove the
 *          prepare calls without also removing this guard.
 * @warning It cannot see an address kept in a heap block: that of a `std::deque` in Microsoft's
 *          library, those the nodes of a `std::map` or a `std::list` hold in libstdc++ and libc++.
 */
/// The three words every event opens with -- the header, `dest`, `source` -- are routing, never a
/// payload pointer, and the two identities are 64-bit values that READ as addresses: a generation-1
/// `ActorId` is `0x0000'0001'cc'ssssss`, which is exactly the band where macOS arm64 maps a process's
/// first regions when its ASLR slide is small. Measured on the 3.3.0 candidate: the per-core receive
/// buffer landed at `0x1'00ff'0000` and the reply's `source` -- the core-0 metrics registry,
/// `0x1'00ff'0001` -- sat 1 byte inside its own event's range, 3 times in 20 000 launches of
/// `qb-core-test-system-metrics-scrape` (Huly QB-1140). So the scan starts after the routing words,
/// only a target inside the PAYLOAD counts (a self-pointer never addresses the routing header), and a
/// payload word that merely repeats `dest` or `source` -- an event carrying the id it came from -- is
/// the same identity, not a pointer.
constexpr std::size_t routing_header_bytes = 3 * sizeof(std::uint64_t);
static_assert(sizeof(ActorId) == sizeof(std::uint64_t), "the routing header is three 64-bit words");

[[nodiscard]] bool
event_points_into_itself(Event const &event) noexcept {
    const auto *const   base    = reinterpret_cast<const unsigned char *>(&event);
    const std::size_t   bytes   = event.getSize(); // bucket_size * QB_LOCKFREE_EVENT_BUCKET_BYTES
    const auto          lo      = reinterpret_cast<std::uintptr_t>(base);
    const auto          hi      = lo + bytes;
    const auto          payload = lo + routing_header_bytes;
    const std::uint64_t dest    = event.getDestination().raw64();
    const std::uint64_t source  = event.getSource().raw64();

    for (std::size_t off = routing_header_bytes; off + sizeof(std::uintptr_t) <= bytes; off += alignof(std::uintptr_t)) {
        std::uintptr_t word = 0;
        std::memcpy(&word, base + off, sizeof(word));
        if (word >= payload && word < hi && word != dest && word != source)
            return true;
    }
    return false;
}
} // namespace
#endif // !NDEBUG

bool
SharedCoreCommunication::send(CoreId const source_index, Event const &event) const noexcept {
    if (event.bucket_size != 1) [[unlikely]]
        return send_large(source_index, event);
#ifndef NDEBUG
    if (unlikely(event_points_into_itself(event))) {
        QB_LOG_CRIT("Event[" << qb::event_type_name(event.getID()) << '#' << event.getID() << "] from " << event.getSource() << " to "
                             << event.getDestination()
                             << " holds a pointer into its own storage, so it cannot be delivered cross-core: "
                                "the transport relocates events with memcpy and never runs the source destructor. "
                                "Use qb::string<N> for inline text, or keep the data on the heap behind a "
                                "shared_ptr/unique_ptr member. A by-value std::string is the usual cause "
                                "(short strings are self-referential on libstdc++).");
        assert(false
               && "qb: event payload is not trivially relocatable (holds a pointer into itself) — "
                  "see the QB_LOG_CRIT above and Actor::push's @warning");
    }
#endif
    const CoreId dest_index = _core_set.resolve(event.dest.index());
    auto        &mailbox    = *_mail_boxes[dest_index];
    struct SingleCopy {
        Event const &event;
        QB_MSVC_FORCEINLINE void
        operator()(EventBucket *first, std::size_t, EventBucket *, std::size_t) const noexcept {
            detail::event_wire::copy_transport_bucket(first, event);
        }
    };
    // The physical producer index remains the caller's, including forwarded events.
    if (!mailbox.ringOf(source_index).enqueue_with(1, SingleCopy{event}))
        return false;
    mailbox.notify();
    return true;
}

bool
SharedCoreCommunication::send_large(CoreId const source_index, Event const &event) const noexcept {
#ifndef NDEBUG
    if (unlikely(event_points_into_itself(event))) {
        QB_LOG_CRIT("Event[" << qb::event_type_name(event.getID()) << '#' << event.getID() << "] from " << event.getSource() << " to "
                             << event.getDestination()
                             << " holds a pointer into its own storage, so it cannot be delivered cross-core: "
                                "the transport relocates events with memcpy and never runs the source destructor. "
                                "Use qb::string<N> for inline text, or keep the data on the heap behind a "
                                "shared_ptr/unique_ptr member. A by-value std::string is the usual cause "
                                "(short strings are self-referential on libstdc++).");
        assert(false
               && "qb: event payload is not trivially relocatable (holds a pointer into itself) — "
                  "see the QB_LOG_CRIT above and Actor::push's @warning");
    }
#endif
    // `source_index` MUST be the PHYSICAL core whose thread is calling (the
    // caller's `_resolved_index`), NOT `_core_set.resolve(event.source.index())`.
    // Each MPSC producer slot is a single-producer ring; deriving it from
    // `event.source` let a `forward()` — which preserves the original sender —
    // write another core's slot concurrently with that core itself, a two-writer
    // data race that tears the ring's write index / bucket bytes.
    const CoreId dest_index = _core_set.resolve(event.dest.index());

    if (static_cast<bool>(_mail_boxes[dest_index]->enqueue(source_index, reinterpret_cast<const EventBucket *>(&event), event.bucket_size))) {
        _mail_boxes[dest_index]->notify();
        return true;
    }

    return false;
}

bool
SharedCoreCommunication::send_reply(CoreId const source_index, Event &event) const noexcept {
    if (event.bucket_size != 1) [[unlikely]]
        return send_reply_large(source_index, event);
#ifndef NDEBUG
    if (unlikely(event_points_into_itself(event))) {
        QB_LOG_CRIT("Event[" << qb::event_type_name(event.getID()) << '#' << event.getID() << "] from " << event.getSource() << " to "
                             << event.getDestination()
                             << " holds a pointer into its own storage, so it cannot be delivered cross-core: "
                                "the transport relocates events with memcpy and never runs the source destructor. "
                                "Use qb::string<N> for inline text, or keep the data on the heap behind a "
                                "shared_ptr/unique_ptr member. A by-value std::string is the usual cause "
                                "(short strings are self-referential on libstdc++).");
        assert(false
               && "qb: event payload is not trivially relocatable (holds a pointer into itself) — "
                  "see the QB_LOG_CRIT above and Actor::push's @warning");
    }
#endif
    const CoreId dest_index = _core_set.resolve(event.source.index());
    auto        &mailbox    = *_mail_boxes[dest_index];
    struct SingleReplyFill {
        Event &event;
        QB_MSVC_FORCEINLINE void
        operator()(EventBucket *first, std::size_t, EventBucket *, std::size_t) const noexcept {
            detail::event_wire::copy_reply(first, event, QB_LOCKFREE_EVENT_BUCKET_BYTES);
            const ActorId previous = event.dest;
            event.dest             = event.source;
            event.source           = previous;
            event.state.bits.alive = 1;
        }
    };
    if (!mailbox.ringOf(source_index).enqueue_with(1, SingleReplyFill{event}))
        return false;
    mailbox.notify();
    return true;
}

bool
SharedCoreCommunication::send_reply_large(CoreId const source_index, Event &event) const noexcept {
#ifndef NDEBUG
    if (unlikely(event_points_into_itself(event))) {
        QB_LOG_CRIT("Event[" << qb::event_type_name(event.getID()) << '#' << event.getID() << "] from " << event.getSource() << " to "
                             << event.getDestination()
                             << " holds a pointer into its own storage, so it cannot be delivered cross-core: "
                                "the transport relocates events with memcpy and never runs the source destructor. "
                                "Use qb::string<N> for inline text, or keep the data on the heap behind a "
                                "shared_ptr/unique_ptr member. A by-value std::string is the usual cause "
                                "(short strings are self-referential on libstdc++).");
        assert(false
               && "qb: event payload is not trivially relocatable (holds a pointer into itself) — "
                  "see the QB_LOG_CRIT above and Actor::push's @warning");
    }
#endif
    const CoreId dest_index = _core_set.resolve(event.source.index());
    auto        &mailbox    = *_mail_boxes[dest_index];
    auto        &ring       = mailbox.ringOf(source_index);
    struct ReplyFill {
        Event &event;
        QB_MSVC_FORCEINLINE void
        operator()(EventBucket *first, std::size_t first_count, EventBucket *second, std::size_t second_count) const noexcept {
            const std::size_t bytes = first_count * QB_LOCKFREE_EVENT_BUCKET_BYTES;
            detail::event_wire::copy_reply(first, event, bytes);
            if (second_count)
                std::memcpy(second, reinterpret_cast<unsigned char const *>(&event) + bytes, second_count * QB_LOCKFREE_EVENT_BUCKET_BYTES);
            // Only header fields are touched. All payload copies finish before release;
            // the receiver may destroy its relocated payload immediately after publication.
            const ActorId previous = event.dest;
            event.dest             = event.source;
            event.source           = previous;
            event.state.bits.alive = 1;
        }
    };
    if (!ring.enqueue_with(event.bucket_size, ReplyFill{event}))
        return false;
    mailbox.notify();
    return true;
}

SharedCoreCommunication::RunSent
SharedCoreCommunication::send_run(CoreId const source_index, CoreId const dest_index, EventBucket const *const buckets, std::size_t const run,
                                  std::size_t const events) const noexcept {
    auto &mailbox = *_mail_boxes[dest_index];
    auto &ring    = mailbox.ringOf(source_index);

    // Ask for the whole run: the snapshot of the consumer's index proves it without a cross-line
    // read in the steady state, and is refreshed only when it cannot.
    const std::size_t room = ring.write_room(run);
    RunSent           sent{run, events};
    if (unlikely(room < run)) {
        // Cut at the last whole event that fits. The walk is the cold path — a ring this close
        // to full means the consumer is the slower side, and the per-event backoff in
        // `__flush_all__` is what handles that regime.
        sent = {};
        for (auto const *cur = buckets, *const end = buckets + run; cur < end;) {
            const std::size_t width = reinterpret_cast<Event const *>(cur)->bucket_size;
            if (sent.buckets + width > room)
                break;
            sent.buckets += width;
            ++sent.events;
            cur += width;
        }
        if (!sent.buckets)
            return sent;
    }
#ifndef NDEBUG
    for (auto const *cur = buckets, *const end = buckets + sent.buckets; cur < end;) {
        auto const &event = *reinterpret_cast<Event const *>(cur);
        if (unlikely(event_points_into_itself(event))) {
            QB_LOG_CRIT("Event[" << qb::event_type_name(event.getID()) << '#' << event.getID() << "] from " << event.getSource() << " to "
                                 << event.getDestination()
                                 << " holds a pointer into its own storage, so it cannot be delivered cross-core: "
                                    "the transport relocates events with memcpy and never runs the source destructor. "
                                    "Use qb::string<N> for inline text, or keep the data on the heap behind a "
                                    "shared_ptr/unique_ptr member. A by-value std::string is the usual cause "
                                    "(short strings are self-referential on libstdc++).");
            assert(false
                   && "qb: event payload is not trivially relocatable (holds a pointer into itself) — "
                      "see the QB_LOG_CRIT above and Actor::push's @warning");
        }
        cur += event.bucket_size;
    }
#endif
    [[maybe_unused]] const std::size_t written = ring.template enqueue<true>(buckets, sent.buckets);
    assert(written == sent.buckets && "write_room() proved the room, so enqueue<true> cannot refuse it");
    mailbox.notify();
    return sent;
}

SharedCoreCommunication::Mailbox &
SharedCoreCommunication::getMailBox(CoreId const id) const noexcept {
    return *_mail_boxes[_core_set.resolve(id)].get();
}

void
SharedCoreCommunication::dispose_residual_mailbox_events() noexcept {
    // Type-erased disposal through the global static registry shared by every router::memh
    // instance; a default-constructed router suffices (it carries no per-core state for the
    // dispose path). Each surviving mailbox event is a byte-copy whose producer abandoned its
    // pipe copy without freeing the payload, so the mailbox copy is the sole owner — dispose
    // it exactly once.
    //
    // This MUST use the copy-out `consume_all(func, scratch, chunk)` — what the live receive
    // path uses (`VirtualCore::__receive__`) — and NOT the in-place `consume_all(func)`, which
    // walks the ring storage IN PLACE, so when the readable range wraps the end of the ring it
    // invokes the functor TWICE, on two disjoint segments. Events are bucket-granular with no
    // wrap alignment (the producer's `enqueue` splits them with a two-section memcpy), so a
    // multi-bucket event straddling the wrap is torn in half: the first call sees a header whose
    // `bucket_size` runs past the segment and disposes an event whose payload bytes are not
    // there — running `~std::string` / `~std::vector` on out-of-range memory — and the second
    // call reinterprets that event's TAIL buckets as a fresh event header and disposes a bogus
    // type. A saturated mailbox (exactly the state this teardown sweep exists for) is guaranteed
    // to wrap. Copying out first yields one contiguous, event-aligned batch per producer ring.
    router::memh<Event> disposer;
    for (auto &mb : _mail_boxes) {
        if (!mb)
            continue;
        mb->consume_all(
            [&disposer](EventBucket *buffer, std::size_t const nb_buckets) {
                std::size_t i = 0;
                while (i < nb_buckets) {
                    auto      &event = *reinterpret_cast<Event *>(buffer + i);
                    const auto bsz   = event.bucket_size;
                    if (bsz == 0)
                        break; // defensive: malformed event, avoid a zero-stride infinite loop
                    disposer.dispose(event);
                    i += bsz;
                }
            },
            _drain.get(), MaxRingEvents);
    }
}

CoreId
SharedCoreCommunication::getNbCore() const noexcept {
    return static_cast<CoreId>(_core_set.getNbCore());
}
// !SharedCoreCommunication

static_assert(std::atomic<unsigned int>::is_always_lock_free, "Main signal generations must stay lock-free to remain signal-handler-safe");

std::array<std::atomic<unsigned int>, Main::SignalSlots> Main::_signal_raised{};
std::atomic<unsigned int>                                Main::_signal_generation{0};

namespace {
// A worker can fail in __workflow__ immediately after the startup barrier and overwrite its ready count before
// Main::start -- or a peer still waiting at the barrier -- reads it. Keep that runtime error distinct from every
// startup sentinel plus the maximum barrier count: neither reader takes it for a start that was refused.
constexpr uint64_t kRuntimeExceptionThrown = static_cast<uint64_t>(VirtualCore::Error::ExceptionThrown) | (1ull << 13u);
static_assert(kRuntimeExceptionThrown > static_cast<uint64_t>(VirtualCore::Error::ExceptionThrown) + qb::MaxCores);
} // namespace

void
Main::onSignal(int const signum) noexcept {
    static_assert(static_cast<std::size_t>(SIGINT) < SignalSlots && static_cast<std::size_t>(SIGTERM) < SignalSlots,
                  "the terminal signals must have a slot");
    // Signal-handler context: lock-free atomic read-modify-writes only. The signal's own slot first,
    // then the global generation with release ordering, so a core that observes the new generation
    // (acquire) also observes the slot -- see Main::_signal_raised. A signum outside the slots (none
    // the platform defines) still advances the generation: the scan finds nothing new, as before.
    if (signum > 0 && static_cast<std::size_t>(signum) < SignalSlots)
        _signal_raised[static_cast<std::size_t>(signum)].fetch_add(1u, std::memory_order_relaxed);
    _signal_generation.fetch_add(1u, std::memory_order_release);
}

Main::Main()
    : _stop_source()
    , _shared_com(nullptr)
    , _is_running(false) {}

Main::~Main() noexcept {
    if (_is_running) {
        // Ensure every worker receives a stop request before the engine object
        // is torn down. `qb::jthread` destructors will then request_stop() and
        // join automatically, but requesting here shortens the shutdown path
        // for workers that are currently parking on a high-latency mailbox.
        _stop_source.request_stop();
        // ...and move the signal generation, which is the ONE value a core's pass reads: the scan it
        // triggers finds the token requested and delivers the virtual SIGINT (Huly QB-65). The
        // request above happens-before this release, so the core's acquire sees it.
        _signal_generation.fetch_add(1u, std::memory_order_release);
        join();
    }
    release_shared_com(); // every core has joined, here or in a failed start
}

void
Main::release_shared_com() noexcept {
    if (!_shared_com)
        return;
    std::array<CoreId, MaxCores> built_order{}; // the order SharedCoreCommunication's constructor walked this map in
    std::size_t                  built = 0;
    for (const auto &index : _core_initializers | std::views::keys)
        built_order[built++] = index;
    _shared_com->release_mailboxes({built_order.data(), built});
    _shared_com.reset();
}

namespace {
[[maybe_unused]] std::string // read by a log line alone
cpu_list(std::span<unsigned const> const cpus) {
    std::string out{"{"};
    for (auto cpu : cpus) {
        if (out.size() > 1)
            out += ',';
        out += std::to_string(cpu);
    }
    out += '}';
    return out;
}

/// The CPUs core @p index is pinned to, on its own thread before its init (Huly QB-1081): `qb::detail::place_thread`
/// over @p inherited, the mask `start()` read once for every core (Huly QB-1111) -- on Linux the calling thread's,
/// which every core thread starts with, on Windows the process's. An explicit CPU outside that mask is left out and
/// named in the log.
std::vector<unsigned>
place_core(CoreId const index, CoreIdSet const &affinity, bool const explicit_request, std::span<unsigned const> const inherited) {
    std::vector<unsigned> requested;
    if (explicit_request) {
        for (const auto cpu : affinity)
            if (cpu < static_cast<CoreId>(qb::MaxCores)) // `qb::NoAffinity` and every id past the set's range: no CPU
                requested.push_back(cpu);
    }
    auto placement = detail::place_thread(index, requested, explicit_request, inherited);
    if (!placement.refused.empty())
        QB_LOG_WARN("VirtualCore(" << index << ") affinity: CPU " << cpu_list(placement.refused) << " left out, this process may run on "
                                   << cpu_list(inherited) << (placement.pin.empty() ? ": nothing is pinned" : ""));
    return std::move(placement.pin);
}

/// The start warning of Huly QB-1082: a core at latency 0 never parks and never yields its CPU, so more of them than
/// the CPUs this process can run at once preempt one another, and every event between two of them waits for the
/// receiver's next time slice -- measured 320 ns a hop with a CPU each, 0.89 ms with one CPU short (an eight-core
/// chain, WSL2). Said on stderr as well as in the log: a logger nobody initialised drops a warning, and a message that
/// disappears in an ordinary build is the failure being fixed. Read once, before any core exists, over the mask
/// `start()` read for its cores (@p inherited); costs no pass anything.
void
warn_spinning_beyond_usable_cpus(CoreInitializerMap const &initializers, std::span<unsigned const> const inherited) {
    std::size_t spinning = 0;
    for (const auto &initializer : initializers | std::views::values)
        if (initializer.getLatency() <= qb::duration::zero())
            ++spinning;
    if (spinning < 2)
        return; // a process can always run one
    const unsigned usable = detail::usable_cpus(inherited);
    if (spinning <= usable)
        return;
    const std::string text =
        "[Start Sequence] WARNING: " + std::to_string(spinning) + " VirtualCores spin at latency 0 but this process can run only "
        + std::to_string(usable) + (usable == 1 ? " CPU" : " CPUs")
        + " at a time (its affinity mask; on Linux, its cgroup CPU quota): the spinning cores preempt one another and every "
          "event between them waits for a time slice. Give the cores that can wait a latency (CoreInitializer::setLatency) "
          "or run fewer cores.";
    QB_LOG_WARN(text);
    qb::io::cerr() << text << '\n';
}
} // namespace

void
Main::start_thread(CoreSpawnerParameter const &params) noexcept try {
    auto &initializer = params.initializer;
    // Death watch (Huly QB-51): after this core is destroyed with its actors, mark it
    // stopped and tell the cores still running that watched one of its actors (QB-203).
    // Declared first, so it runs last.
    struct StopNotice {
        SharedCoreCommunication &com;
        CoreId                   index;
        CoreId                   resolved_index;
        ~StopNotice() {
            // Publish only after the stack core has destroyed its actors. A late
            // death watch must not report core_stopped while a watched actor's
            // destructor is still running on this thread.
            com.mark_core_stopped(resolved_index);
            VirtualCore::__announce_stop__(com, index);
        }
    } stop_notice{params.shared_com, initializer.getIndex(), params.shared_com._core_set.resolve(params.id)};
    // The actor destructors in VirtualCore's terminal teardown still need the
    // owning-thread context. This guard precedes `core`, hence runs after it.
    struct ThreadContextGuard {
        ~ThreadContextGuard() {
            VirtualCore::__bind_thread__(nullptr);
        }
    } thread_context_guard;
    VirtualCore core(initializer.getIndex(), params.shared_com);
    // The signals raised before this engine's start are not its core's to deliver (Huly QB-364).
    core._last_signal_generation = params.signal_mark.generation;
    core._signal_seen            = params.signal_mark.raised;
    // Wire the engine-wide `qb::stop_token` so `__workflow__` can observe
    // cooperative cancellation requests issued via `qb::stop_source`.
    core.__set_stop_token__(params.stop_token);
    VirtualCore::__bind_thread__(&core);
    io::async::init();
    (void) io::async::listener::current.loop(); // built here, where a refusal fails the start; the setter below cannot throw
    io::async::listener::current.set_io_poll_interval(initializer.getIoPollInterval());
    core._dead_letter_handler = std::move(initializer._dead_letter_handler); // before any actor runs (Huly QB-163)
    core._pass_timing         = initializer.getPassTiming();                 // read once, by __workflow__ (Huly QB-165)

    // Withdraw the listener on every exit before the core's terminal teardown.
    // StopNotice publishes stopped only after that teardown is complete.
    struct ExitGuard {
        VirtualCore &core;
        ~ExitGuard() {
            // Withdraw the io loop the core published to its mailbox (`VirtualCore::__init__`)
            // before this thread's `listener::current` is destroyed: a producer that saw the
            // core parked inside its loop must find either a live listener or none. Under the
            // mailbox mutex, so a `wake()` already in flight completes first. Idempotent, and
            // harmless when init never got as far as publishing.
            core._mail_box.detach_loop();
        }
    } exit_guard{core};

    bool entered_workflow = false;
    try {
        // Init VirtualCore
        auto &core_factory = initializer._actor_factories;
        // The pool the factories reserved their incarnations in becomes the core's: a dynamic actor draws from it
        // and can never take a factory's promise (QB-263, QB-970).
        core.__install_id_pool__(initializer._ids);
        const auto cpus = place_core(initializer.getIndex(), initializer.getAffinity(), initializer._affinity_explicit,
                                     params.inherited_cpus);                     // Huly QB-1081, QB-1111
        if (!core.__predicted_ids_hold__(initializer) || !core.__init__(cpus)) { // the first: Huly QB-1007
            QB_LOG_CRIT(core << " Init Failed");
            params.sync_start.store(VirtualCore::Error::BadInit, std::memory_order_release);
        } else if (core_factory.empty()) {
            QB_LOG_CRIT(core << " Started with 0 Actor");
            params.sync_start.store(VirtualCore::Error::NoActor, std::memory_order_release);
        } else {
            // Each factory was reserved its incarnation by `CoreInitializer::addActor`, in registration order, and
            // `__generate_id__` / `__generate_service_id__` hand it to the actor's base constructor: a reentrant
            // child reserves a fresh one and cannot steal a later factory's promise (QB-263). A factory that fails
            // -- its constructor threw, its onInit() returned false -- gives its reservation back exactly once, with
            // the slot's generation advanced (QB-970); the ones never reached are released with the pool.
            bool failed = false;
            for (auto const &factory : core_factory) {
                struct FactoryPromiseScope {
                    VirtualCore &core;
                    ActorId      previous;
                    ActorId      reserved;
                    bool         admitted = false;
                    ~FactoryPromiseScope() noexcept {
                        if (!admitted)
                            core.__rollback_failed_admission__(reserved);
                        core._factory_actor_id = previous;
                    }
                } promise{core, core._factory_actor_id, factory->reserved_id()};
                core._factory_actor_id = promise.reserved;
                ++core._others; // each constructor is a run of its own (`qb::io::async::detail::current_run()`)
                promise.admitted = core.appendActor(std::unique_ptr<Actor>(factory->create()), promise.reserved);
                if (!promise.admitted) {
                    failed = true;
                    break;
                }
            }
            if (failed || !core.__init__actors__()) {
                QB_LOG_CRIT("Actor at " << core << " failed to init");
                params.sync_start.store(VirtualCore::Error::BadActorInit, std::memory_order_release);
            }
        }
        initializer.clear();
        if (!__wait__all__cores__ready(params.shared_com.getNbCore(), params.sync_start))
            return;
        entered_workflow = true;
        core.__workflow__();
    } catch (const std::exception &e) {
        QB_LOG_CRIT("Exception thrown on " << core << " what:" << e.what());
        params.sync_start.store(entered_workflow ? kRuntimeExceptionThrown : VirtualCore::Error::ExceptionThrown, std::memory_order_release);
        initializer.clear();
    } catch (...) {
        // A non-std::exception throw would otherwise escape this noexcept
        // function and std::terminate — and skip the stopped-flag publish.
        QB_LOG_CRIT("Non-standard exception thrown on " << core);
        params.sync_start.store(entered_workflow ? kRuntimeExceptionThrown : VirtualCore::Error::ExceptionThrown, std::memory_order_release);
        initializer.clear();
    }
} catch (...) {
    // The core could not be built: a start that failed, told before the barrier the others wait at.
    params.sync_start.store(VirtualCore::Error::ExceptionThrown, std::memory_order_release);
    params.initializer.clear();
}

// The start barrier's wait, shared by the cores (`__wait__all__cores__ready`) and by the
// calling thread in `start(true)`: a ONE-SHOT rendezvous that spins briefly for the common case
// (peers a few microseconds apart), then YIELDS its time slice, then SLEEPS in short quanta.
// A barrier that only ever spins is wrong for the case where the arrivals outnumber the CPUs:
// with `hardware_concurrency()` cores (which ignores affinity masks and cgroup quotas, so a
// container sees the host's count) plus the calling thread's own wait, the last core to arrive
// competes for a CPU against every core already waiting for it. Measured under TSan on a
// 24-vCPU WSL2 before the yield: 23 spinners held TSan's atomics lock in read mode
// continuously, the 24th core's `fetch_add` — a writer on that lock — never got in, and
// `MainLifecycle.StopMultiCoreGracefulNoError` hung past its 600 s timeout at ANY CPU count
// (`taskset -c 0-1` included). And a barrier that only ever YIELDS is not enough either when
// there is nobody to yield to: with one CPU per waiter, `yield()` returns at once and the
// waiters' acquire loads keep re-taking that same lock, so the last core's every atomic op
// during its init is a writer queueing behind 23 readers — measured on the same host, the
// multi-core lifecycle tests ranged from 0.1 s to 30 s per run, on nothing but the scheduler's
// mood. A 50 µs sleep after the yield phase leaves the lock idle between polls, the last core
// initialises at full speed, and an engine whose cores arrive more than ~100 µs apart pays at
// most one quantum once. A release build never notices any of it: a load is a cache hit there.
namespace {
class start_pause {
    unsigned _polls = 0;

public:
    void
    operator()() noexcept {
        constexpr unsigned kSpinsBeforeYield  = 1024;
        constexpr unsigned kYieldsBeforeSleep = 256;
        constexpr auto     kSleepQuantum      = std::chrono::microseconds{50};
        if (++_polls < kSpinsBeforeYield)
            spin_loop_pause();
        else if (_polls < kSpinsBeforeYield + kYieldsBeforeSleep)
            std::this_thread::yield();
        else {
            _polls = kSpinsBeforeYield + kYieldsBeforeSleep;
            std::this_thread::sleep_for(kSleepQuantum);
        }
    }
};

void
wait_sync_start(std::atomic<uint64_t> &sync_start, std::size_t const nb_core, uint64_t &ret) noexcept {
    start_pause pause;
    do {
        pause();
        ret = sync_start.load(std::memory_order_acquire);
    } while (ret < nb_core);
}
} // namespace

bool
Main::__wait__all__cores__ready(std::size_t const nb_core, std::atomic<uint64_t> &sync_start) noexcept {
    sync_start.fetch_add(1, std::memory_order_acq_rel);
    uint64_t ret = 0;
    wait_sync_start(sync_start, nb_core, ret);
    return ret < VirtualCore::Error::BadInit || ret >= kRuntimeExceptionThrown; // a peer's error past the barrier
}

void
Main::setLatency(qb::duration const latency) {
    for (auto &initializer : _core_initializers | std::views::values)
        initializer.setLatency(latency);
}

void
Main::setIdleSpin(qb::duration const idle_spin) {
    for (auto &initializer : _core_initializers | std::views::values)
        initializer.setIdleSpin(idle_spin);
}

qb::CoreIdSet
Main::usedCoreSet() const {
    qb::CoreIdSet ret;
    for (const auto &index : _core_initializers | std::views::keys)
        ret.emplace(index);
    return ret;
}

void
Main::start(bool async) {
    if (_is_running)
        return;
    if (_core_initializers.empty()) {
        _sync_start.store(VirtualCore::Error::BadInit, std::memory_order_release);
        QB_LOG_CRIT("[Start Sequence] Failed: No Core registered");
        return;
    }
    // The calling thread's mask, read ONCE for every core (Huly QB-1111): what the cores are placed in and what the
    // warning counts. A local, like `signal_mark` below: every core reads it before the start barrier.
    const std::vector<unsigned> inherited = detail::inherited_cpus();
    warn_spinning_beyond_usable_cpus(_core_initializers, inherited); // Huly QB-1082

    // This engine's cores deliver the signals raised from here on, and none before (Huly QB-364). The counts are
    // read, never reset: the cores of an engine already running compare their own cursors with them, and a reset
    // under them erased a signal they had not seen yet and replayed one they had. The generation first, then the
    // slots: a signal whose slot this reading misses moves the generation past it, so the cores scan for it.
    detail::signal_mark signal_mark; // taken by every core before the start barrier, which this call waits for
    signal_mark.generation = _signal_generation.load(std::memory_order_acquire);
    for (std::size_t signum = 0; signum < SignalSlots; ++signum)
        signal_mark.raised[signum] = _signal_raised[signum].load(std::memory_order_relaxed);
    // No core runs until the last thread exists (Huly QB-1306): a start that is refused one has called no factory, and can be
    // made again. Everything the threads read outlives them: a launch that fails joins them before it goes.
    auto communication = std::make_unique<SharedCoreCommunication>(_core_initializers);
    enum class Launch { waiting, run, cancel };
    std::atomic<Launch>      launch{Launch::waiting};
    std::vector<qb::jthread> workers;
    const auto               count = _core_initializers.size() - (async ? 0u : 1u);
    workers.reserve(count);
    const auto stop_token = _stop_source.get_token();
    auto       it         = _core_initializers.begin();
    try {
        for (; workers.size() < count; ++it) {
            CoreSpawnerParameter params{it->first, it->second, *communication, _sync_start, stop_token, signal_mark, inherited};
            workers.emplace_back([this, params, &launch] {
                Launch      state;
                start_pause pause; // the start barrier's: the starting thread, which writes `launch`, is waited for by them all
                while ((state = launch.load(std::memory_order_acquire)) == Launch::waiting)
                    pause();
                if (state == Launch::run)
                    start_thread(params);
            });
        }
    } catch (...) {
        launch.store(Launch::cancel, std::memory_order_release);
        throw; // workers join before communication is destroyed
    }

    release_shared_com(); // a failed start's mailboxes: their blocks go back to the region cache
    _shared_com = std::move(communication);
    _cores      = std::move(workers);
    _sync_start.store(0, std::memory_order_release);
    _is_running = true;
    // Before the first core is launched (Huly QB-1070): an actor's onInit() runs before the start barrier and the
    // first passes right after it, both while this call is still under way. A SIGTERM raised then -- or the
    // console's SIGBREAK on Windows -- met the disposition the process had before the engine: by default, its end.
    Main::install_default_signals();
    launch.store(Launch::run, std::memory_order_release);
    if (!async) {
        // Synchronous fallback: the caller becomes the last worker, its stop token wired as theirs. Its core pins this thread;
        // the thread's affinity is put back however the core returns -- start_thread never throws (Huly QB-1083). It stayed on
        // its core's CPU before, and every thread it started after inherited that one CPU.
        const auto caller_affinity = detail::current_thread_affinity();
        start_thread({it->first, it->second, *_shared_com, _sync_start, stop_token, signal_mark, inherited});
        if (const int error = detail::restore_thread_affinity(caller_affinity); error != 0) {
            try {
                QB_LOG_WARN("[Main] the calling thread's affinity could not be put back: " << std::system_category().message(error));
            } catch (std::bad_alloc const &) {
                QB_LOG_WARN("[Main] the calling thread's affinity could not be put back, error " << error);
            }
        }
    } else {
        // The cores' own cadence at the barrier: one more competitor for a CPU while the last core initialises, it backs off.
        uint64_t ret = 0;
        wait_sync_start(_sync_start, _cores.size(), ret);
    }

    // A runtime exception can overtake this load after every core passed the barrier. Only a startup failure requires joining
    // here: on a runtime failure another core may still be live and need the caller to stop it.
    const auto start_state = _sync_start.load(std::memory_order_acquire);
    if (start_state >= VirtualCore::Error::BadInit && start_state < kRuntimeExceptionThrown) {
        join(); // keep shared resources and initializers alive until every failed worker exits
        _is_running = false;
#ifdef QB_WITH_LOGGING // else the line below is the one
        QB_LOG_CRIT("[Main] Init Failed");
#endif
        std::cerr << "CRITICAL: Core Init Failed -> show logs to have more details" << std::endl;
    }
}

bool
Main::hasError() const noexcept {
    return _sync_start.load(std::memory_order_acquire) >= VirtualCore::Error::BadInit;
}

void
Main::stop() noexcept {
    // This path is documented as signal-handler-safe. C++ permits plain
    // lock-free atomic operations in signal handlers; the static_assert above
    // keeps that contract explicit.
    // A SIGINT raised by hand: its slot, then the generation, exactly like onSignal() -- so stop() is
    // honoured after any earlier signal, and a signal raised after it cannot hide it (Huly QB-65).
    _signal_raised[static_cast<std::size_t>(SIGINT)].fetch_add(1u, std::memory_order_relaxed);
    _signal_generation.fetch_add(1u, std::memory_order_release);
}

void
Main::join() {
    // C++20: `qb::jthread::join()` may be invoked explicitly; if the caller
    // skips this, the destructor of each element in `_cores` will request
    // a stop and join automatically. We still expose `join()` for users who
    // explicitly want to block until all workers terminate.
    for (auto &core : _cores) {
        if (core.joinable())
            core.join();
    }
    // Every worker has now terminated: it is safe (single-threaded) to free any event left in
    // a mailbox by a peer's final flush that landed after the destination core stopped
    // draining. Idempotent — a second join() (e.g. from ~Main after an explicit join) sweeps
    // already-empty mailboxes.
    if (_shared_com)
        _shared_com->dispose_residual_mailbox_events();
}

CoreInitializer &
Main::core(CoreId const index) {
    if (_is_running)
        throw std::runtime_error("Cannot access to CoreInitializers while engine is running");
    const auto &it = _core_initializers.find(index);
    if (it != _core_initializers.cend())
        return it->second;
    // Reject `qb::NoAffinity`, overflow values, and anything past the bitset
    // capacity used by `CoreSet` / `CoreIdBitSet`. `qb::MaxCores` is the
    // single source of truth (see `qb/src/qb/core/ActorId.h`), so no
    // magic number ever shows up at a call site.
    if (index >= static_cast<CoreId>(qb::MaxCores))
        throw std::range_error("Max core id managed by qb is " + std::to_string(qb::MaxCores - 1));
    return _core_initializers.emplace(index, index).first->second;
}

namespace {
// Install a signal disposition. On POSIX use sigaction() rather than
// std::signal(): the latter has implementation-defined semantics and, under the
// historical System-V behaviour, resets the handler to SIG_DFL after the first
// delivery — so a second SIGINT/SIGTERM would terminate the process instead of
// triggering the graceful shutdown a second time. sigaction with no
// SA_RESETHAND keeps the handler installed; SA_RESTART avoids spuriously
// failing slow syscalls. On Windows, std::signal is the only portable option.
void
install_signal(int signum, void (*handler)(int)) noexcept {
#if defined(_WIN32) || defined(_WIN64)
    std::signal(signum, handler);
#else
    struct sigaction sa{};
    sa.sa_handler = handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = (handler == SIG_DFL || handler == SIG_IGN) ? 0 : SA_RESTART;
    ::sigaction(signum, &sa, nullptr);
#endif
}
#if defined(_WIN32) || defined(_WIN64)
// The Windows console-control bridge (Huly QB-3). SIGTERM is never OS-delivered on Windows:
// the one console event a supervisor can target at a process group is CTRL_BREAK, and the
// MSVC CRT's own console handler raises it — and CTRL_CLOSE — as SIGBREAK for std::signal.
// Translating SIGBREAK to the SIGTERM the rest of the pipeline already speaks means
// cross-platform actor code (`on(SignalEvent{SIGTERM})`, the default kill path, the two
// tier-7 example tails) works on Windows with no #ifdef of its own. The translation lives
// in THIS handler, installed only by the default set below: a user who explicitly
// registerSignal(SIGBREAK)s still receives SIGBREAK untranslated.
// (CTRL_CLOSE grants ~5 s before the OS kills the process; the engine's teardown is
// designed to fit well inside that.)
//
// Translation by RE-RAISE, not by calling Main::onSignal directly: onSignal is private to
// Main (this is an anonymous-namespace free function), and std::raise(SIGTERM) delivers to
// whatever handler the line below installed for SIGTERM — the full CRT semantics of the
// signal it becomes. raise() is async-signal-safe, and the CRT runs console handlers on a
// dedicated thread, so the re-raise lands right here on that thread.
void
console_break_as_term(int) noexcept {
    std::raise(SIGTERM);
}
#endif
} // namespace

void
Main::install_default_signals() noexcept {
    // The documented default set (core/Main.h): both terminal signals route through
    // Main::onSignal so every VirtualCore synthesises a SignalEvent and every actor unwinds
    // through the normal kill path. SIGTERM used to be left at its default disposition, which
    // kills the process outright — no actor teardown, no final cross-core flush — even though
    // it is exactly what a container runtime or service manager sends to stop a process.
    // SIGTERM is a standard C signal, so this is portable; on Windows the OS never delivers it
    // but installing the handler is harmless and keeps behaviour uniform.
    Main::registerSignal(SIGINT);
    Main::registerSignal(SIGTERM);
#if defined(_WIN32) || defined(_WIN64)
    // The console-control bridge: CTRL_BREAK / CTRL_CLOSE arrive as SIGBREAK (CRT contract)
    // and leave the engine as a SIGTERM teardown. Without this line the 360-test suite stays
    // green (in-process raise() works) while no supervisor can ever stop a qb server
    // gracefully from outside — the gap the two tier-7 @expect[posix] tails documented.
    install_signal(SIGBREAK, &console_break_as_term);
#endif
}

void
Main::registerSignal(int const signum) noexcept {
    install_signal(signum, &Main::onSignal);
}

void
Main::unregisterSignal(int const signum) noexcept {
    install_signal(signum, SIG_DFL);
}

void
Main::ignoreSignal(int const signum) noexcept {
    install_signal(signum, SIG_IGN);
}

} // namespace qb
