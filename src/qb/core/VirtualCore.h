/**
 * @file qb/core/VirtualCore.h
 * @brief Defines the VirtualCore class, representing a worker thread in the QB Actor Framework.
 *
 * This file contains the definition for the `VirtualCore` class, which is a fundamental
 * component of the QB Actor Framework. Each `VirtualCore` instance typically runs in its
 * own thread and is responsible for managing the lifecycle and event processing for a
 * set of actors assigned to it. It handles event queues, inter-core communication
 * via mailboxes, and the execution of actor event handlers.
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

#ifndef QB_CORE_H
#define QB_CORE_H
#include <memory>
#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <cstdint>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

#if defined(unix) || defined(__unix) || defined(__unix__)
#include <cerrno>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>
#elif defined(_WIN32) || defined(_WIN64)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif // !WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <process.h>
#include <windows.h>
#endif

// include from qb
#include <qb/system/allocator/pipe.h>
#include <qb/system/container/unordered_map.h>
#include <qb/system/event/router.h>
#include <qb/system/lockfree/mpsc.h>
#include <qb/system/time.h>
#include <qb/utility/compat.h>
#include "Actor.h"
#include "DeathWatch.h"
#include "detail/actor_id_pool.h"
#include "Event.h"
#include "ICallback.h"
#include "Main.h"
#include "Pipe.h"

namespace qb {

/*!
 * @class VirtualCore
 * @ingroup Engine
 * @brief Manages a virtual processing core (worker thread) in the actor system.
 * @details
 * A VirtualCore is responsible for executing actors assigned to it. It runs an
 * event loop that processes incoming events for its actors, manages actor lifecycles
 * (initialization, termination), and handles inter-core communication by dispatching
 * events to and from other VirtualCores via mailboxes.
 * Each VirtualCore typically runs in its own dedicated thread.
 */
class VirtualCore : detail::service_registry_seal {
    // `inline` + QB_ABI_ANCHOR, NOT an out-of-line definition in VirtualCore.cpp: an out-of-line
    // thread_local emits a `non-external` TLS descriptor, private to its image, so a host and a
    // statically-linked plugin each got their own "current VirtualCore" on one thread. See
    // qb/utility/abi.h for the measurement.
    QB_ABI_ANCHOR static inline thread_local VirtualCore *_handler = nullptr;
    /// Binds this thread to `core` -- `_handler`, and the core index `Event::__broadcast_here__` compares a
    /// broadcast's to (`Event::__core_scope__.core`, Huly QB-268) -- or to none with `nullptr`. The one writer of
    /// both, so they cannot disagree.
    static void
    __bind_thread__(VirtualCore *const core) noexcept {
        _handler                   = core;
        Event::__core_scope__.core = core != nullptr ? core->_index : Event::NoCoreScope;
        Pipe::__pipe_of_core__     = core != nullptr ? core->_pipe_of_core.data() : nullptr; // Actor::getPipe's table
        // `current_run()`: addresses of the core, which stays where it was built (`service_registry_seal`, its base, is
        // neither copied nor moved), and of the thread that built it, this one.
        qb::io::async::detail::thread_loop().core_runs = core != nullptr ? &core->_runs : nullptr;
    }
    /**
     * @brief Process-wide service tags. First-time registration remains frozen while cores live.
     * @details Actor slots now have a disjoint namespace. Keeping the existing registration
     * refusal is an intentional prototype policy, independent of ordinary pool capacity.
     */
    QB_ABI_ANCHOR static inline std::atomic<ServiceId> _nb_service{0};
    QB_ABI_ANCHOR static inline std::size_t            _live_cores = 0;
    friend struct detail::service_registry_seal;
    /// `TypeId` of a tag -> its `ServiceId`, one table per process: an image whose own `registerIndex<Tag>()` slot is
    /// still 0 finds there the id another image drew, instead of drawing a second one for the same tag.
    /// The whole domain of the tags, so that a registration asks for no memory; read and written under `servicesMutex()`.
    QB_ABI_ANCHOR static inline std::array<ServiceId, std::size_t{1} << 16> _services{};

    QB_ABI_ANCHOR static std::mutex &
    servicesMutex() noexcept {
        static std::mutex mtx;
        return mtx;
    }
    /// `Actor::registerIndex<Tag>()`'s cold path (VirtualCore.cpp): the id of `tag`, registered now if it is new -- or
    /// 0, refused, while a core is alive or once the 16-bit service-tag space is spent. Publishes it in `slot`.
    static ServiceId __register_service__(std::atomic<ServiceId> &slot, TypeId tag) noexcept;
    /// At start (`Main::start_thread`): whether this core owns every reserved identity the initializer promised.
    [[nodiscard]] bool __predicted_ids_hold__(CoreInitializer const &initializer) const noexcept;

public:
    /*!
     * @enum Error
     * @ingroup Engine
     * @brief Error codes for virtual core operations and states.
     *        These flags can be combined to represent multiple error conditions.
     */
    enum Error : uint64_t {
        BadInit         = (1u << 9u),  ///< General initialization error for the VirtualCore.
        NoActor         = (1u << 10u), ///< An expected actor was not found or couldn't be processed.
        BadActorInit    = (1u << 11u), ///< An actor's `onInit()` method returned false or threw an exception.
        ExceptionThrown = (1u << 12u)  ///< An unhandled exception occurred during VirtualCore execution (e.g., in an actor event handler).
    };

    // The startup barrier (Main::start / Main::__wait__all__cores__ready) packs
    // the "cores ready" count and the error sentinels into one atomic counter:
    // a startup sentinel (>= BadInit) means a core failed to start -- the marker of an error PAST the barrier, stored
    // above them all, does not (Main.cpp) -- and any smaller value is the clean ready-count (each core fetch_add(1)).
    // That separation only holds while the largest possible clean count — bounded by the number of cores,
    // i.e. MaxCores — stays strictly below the first error sentinel (BadInit).
    static_assert(static_cast<uint64_t>(qb::MaxCores) < static_cast<uint64_t>(BadInit),
                  "startup-barrier sentinel space (Error::BadInit) must exceed "
                  "MaxCores so a clean ready-count is never mistaken for an error");

private:
    friend class Actor;
    // The request-deadline list, and the pass's monotonic sample, are reached through the thread's current core (Huly QB-189, QB-1199).
    friend void          detail::deadline_arm(detail::request_deadline &, qb::duration, void (*)(void *) noexcept, void *) noexcept;
    friend void          detail::deadline_disarm_armed(detail::request_deadline &) noexcept;
    friend bool          detail::deadlines_armed() noexcept;
    friend std::uint64_t detail::pass_mono_nanos() noexcept;
    // An activation waiter (`ActorHandle::ready_async`) is linked into `_activating` through the thread's core (QB-62).
    friend std::size_t              detail::activation_slots() noexcept; // what a pass walks of `_activating` (QB-1284, tests)
    friend detail::activation_state detail::activation_wait(qb::ActorId, detail::activation_waiter &, void (*)(void *, bool) noexcept,
                                                            void *) noexcept;
    friend std::ptrdiff_t           detail::activation_waiters(qb::ActorId) noexcept; // an entry's waiters, -1 for none (tests)
    // A self-ask is refused in its actor's onInit(), and tells its request from its answer by the dispatch count (QB-1100).
    friend bool detail::ask_self_begin(std::uint64_t, detail::ask_slot &);
    friend bool detail::ask_self_arrival(std::uint64_t, detail::ask_slot &, Event &) noexcept;
    friend class CoroContext;
    friend class Service;
    friend class CoreInitializer;
    friend class Main;
    // The router's report of a unicast it could not deliver reaches the dead-letter path through the thread's current core (Huly QB-163).
    friend void Event::__undelivered__(Event &) noexcept;
    // ... and of a broadcast that names a core the engine does not run (Huly QB-268).
    friend void Event::__broadcast_elsewhere__(Event &) noexcept;
    template <typename>
    friend class ActorHandle; // RefActorHandle is an alias of ActorHandle
    ////////////
    constexpr static const uint64_t MaxRingEvents = ((std::numeric_limits<uint16_t>::max)() + 1) / QB_LOCKFREE_EVENT_BUCKET_BYTES;
    /// Widest event a destination mailbox ring can ever accept — see VirtualCore.cpp.
    static constexpr std::size_t kMaxDeliverableBuckets = SharedCoreCommunication::MaxRingEvents;
    static_assert(kMaxDeliverableBuckets == detail::max_deliverable_buckets,
                  "the runtime drop and the compile-time width check must agree on the ring's ceiling");
    // Types
    using Mailbox     = SharedCoreCommunication::Mailbox;
    using EventBuffer = std::array<EventBucket, MaxRingEvents>;
    /**
     * @brief Instance registry with independent ordinary-slot and service-tag banks.
     * @details Lookup allocates nothing and compares the complete incarnation ID. Growth
     * moves owning pointers, never actors; services never resize a row to their encoded slot.
     */
    using ActorMap    = allocator::region_vector<std::unique_ptr<Actor>>;
    using CallbackMap = qb::unordered_map<ActorId, std::size_t>; // each ticking actor's place in `_callback_list`
    using PipeMap     = std::vector<VirtualPipe>;
    /**
     * @brief The kill queue: ids `killActor()` received since the last reap, in order.
     * @details A vector, not a set. `Actor::kill()` is the only producer and it enqueues
     * an id at most once -- it returns early when `_alive` is already false -- so the
     * set's deduplication was paying a hashed node allocation per kill for an invariant the
     * producer already holds. The reap loop swaps the queue into `_actor_remove_batch` and
     * walks the batch, so a `kill()` issued from a destructor lands in a fresh queue and
     * never in the vector being walked (see `_actor_remove_batch`).
     */
    using RemoveActorList = allocator::detail::region_stack<ActorId>;

    using AvailableIdList = detail::ActorIdPool;

    // Constructor-only base handlers. Keep public registration separate: derived registrations
    // replace these pointers with their own concrete actor type.
    static void __initialize_default_events__(Actor &actor) noexcept;

    /**
     * @brief The dispatch stored in `Actor::_default_on` for a default event registered by `_Actor`.
     * @details Same contract as `router::semh::dispatch_trampoline`: recast to the registering
     *          type, skip a handler that is no longer alive, call `on(event)`. A default event is
     *          never virtual — `Actor::on(KillEvent const &)` and its siblings are plain members —
     *          so this pointer is what lets a derived class that re-registers one replace the base
     *          handler, exactly as the table entry it replaces did.
     */
    template <typename _Actor, typename _Event>
    static void
    default_trampoline(Actor &base, Event &raw) {
        auto &actor = static_cast<_Actor &>(base);
        if (actor.is_alive())
            actor.on(reinterpret_cast<_Event &>(raw));
    }

    /**
     * @brief The router's resolver for one of the five default events (`qb::default_events_t`),
     *        answering from the actor registry instead of a per-type handler table.
     * @details Installed into `_router` once per default event by the constructor, so `route()`
     *          reaches it through the same single table lookup and virtual call as any
     *          `EventResolver<E>`. From there a unicast is `__actor_slot__(dest)` — the bounds
     *          check, the slot load and the `id()` compare every registry lookup already pays —
     *          then the actor's own `_default_on[k]`; a broadcast walks the registry up to its
     *          high-water mark. What it replaces, per actor lifetime: five `key_table` inserts
     *          (32-byte slot, bounds and resize check each) at construction and a walk of every
     *          resolver on the core at removal. It owns no handlers, so `unsubscribe(id)` never
     *          visits it: the dispatch pointers die with the actor.
     *
     *          Broadcast semantics match `semh::route`: the live actors are snapshotted first,
     *          because a handler may spawn an actor and `appendActor` may then grow `_actors`
     *          under the walk; removal is deferred to end-of-frame, so a snapshotted pointer stays
     *          valid, and the trampoline re-checks `is_alive()`. The dispatch pointer is read at
     *          call time rather than snapshotted, so an actor that unregisters mid-broadcast is
     *          not called. Disposal follows `router::internal::EventPolicy::dispose`: the payload
     *          is destroyed when the event was not kept alive by a handler.
     */
    template <typename _Event>
    class DefaultEventResolver final : public router::memh<Event>::IEventResolver {
        static constexpr int k = default_event_index<_Event>;
        static_assert(k >= 0, "DefaultEventResolver: not one of qb::default_events_t");

        VirtualCore const &_core;

        static void
        dispatch(Actor &actor, _Event &event) {
            if (auto *const fn = actor._default_on[static_cast<std::size_t>(k)]; likely(fn != nullptr)) [[likely]]
                fn(actor, event);
            else [[unlikely]]
                Event::__undelivered__(event); // an actor that opted out of this default event
        }

    public:
        explicit DefaultEventResolver(VirtualCore const &core) noexcept
            : router::memh<Event>::IEventResolver(false)
            , _core(core) {}

        void
        resolve(Event &raw) const final {
            auto &event = reinterpret_cast<_Event &>(raw);
            if constexpr (!std::is_trivially_destructible_v<_Event>) {
                // Destroy on return AND while a handler's exception unwinds: a destructor, not a
                // try/catch, which MSVC refuses to inline into (see router::semh::route).
                struct destroy_on_exit {
                    _Event &event;
                    ~destroy_on_exit() {
                        if (!event.is_alive())
                            event.~_Event();
                    }
                } const guard{event};
                route_event(event);
            } else {
                route_event(event);
            }
        }

    private:
        // A member forced inline on MSVC, not a lambda in resolve(): MSVC 19.51 compiled the lambda
        // out of line (191 instructions inline before, an 11-instruction stub plus a call after).
        QB_MSVC_FORCEINLINE void
        route_event(_Event &event) const {
            const auto dest = event.getDestination();
            if (dest.is_broadcast()) {
                if (unlikely(dest.index() != _core._index)) [[unlikely]] {
                    Event::__broadcast_elsewhere__(event); // another core's: reported, disposed by resolve() (QB-268)
                    return;
                }
                using Snapshot             = router::internal::snapshot_stack<Actor *, DefaultEventResolver>; // router.h: why not push_back
                Snapshot         &snapshot = Snapshot::of_thread();
                const std::size_t base     = snapshot.end;
                struct RestoreSnapshot {
                    Snapshot   &entries;
                    std::size_t base;
                    ~RestoreSnapshot() {
                        entries.end = base;
                    }
                } restore{snapshot, base};
                snapshot.push_all([this](auto push) {
                    for (auto const *bank : {&_core._service_actors, &_core._actors})
                        for (auto const &slot : *bank)
                            if (Actor *const actor = slot.get())
                                push(actor);
                });
                const std::size_t end = snapshot.end;
                for (std::size_t i = base; i < end; ++i) {
                    Event::__core_scope__.reached = i * sizeof(Actor *);
                    dispatch(*snapshot.slots[i], event);
                }
            } else if (Actor *const actor = _core.__actor_slot__(dest)) [[likely]] {
                dispatch(*actor, event);
            } else [[unlikely]] {
                Event::__undelivered__(event); // no actor under this id
            }
        }

    public:
        void
        unsubscribe(ActorId const &) final {}
    };

    /**
     * @brief The router's resolver for a death-watch control event (Huly QB-51): a request, its
     *        withdrawal, an answer on its way to a watcher or a stopping core's notice, each
     *        handled by the receiving core itself, never by an actor.
     * @details Installed by the constructor, beside the default events' resolvers, so a control
     *          event from any core finds it whether or not this core ever watched anything.
     */
    /// One end of a watch (Huly QB-51): the actor at the other end, and the watch's ticket.
    struct WatchEntry {
        ActorId       peer;
        std::uint64_t ticket;
    };

    // The messages of the death watch are the only ones whose sender has an answer to a pipe that cannot grow: it keeps them.
    template <typename T>
    static constexpr bool watch_message =
        std::is_same_v<T, detail::WatchDown> || std::is_same_v<T, detail::WatchRequest> || std::is_same_v<T, detail::UnwatchRequest>;

    template <typename _Control>
    class WatchControlResolver final : public router::memh<Event>::IEventResolver {
        VirtualCore &_core;

    public:
        explicit WatchControlResolver(VirtualCore &core) noexcept
            : router::memh<Event>::IEventResolver(false)
            , _core(core) {}

        void
        resolve(Event &raw) const final {
            auto &event = reinterpret_cast<_Control &>(raw);
            if constexpr (std::is_same_v<_Control, detail::WatchRequest>)
                _core.__register_watch__(event.target, event.getSource(), event.ticket);
            else if constexpr (std::is_same_v<_Control, detail::UnwatchRequest>)
                _core.__unregister_watch__(event.target, event.getSource());
            else if constexpr (std::is_same_v<_Control, detail::WatchDown>)
                _core.__on_watch_down__(event.getDestination(), event.getSource(), event.reason, event.ticket);
            else
                _core.__on_core_stopping__(event.getSource().index());
        }

        void
        unsubscribe(ActorId const &) final {}
    };

    //! Types

private:
    // Members
    const CoreId             _index;
    const CoreId             _resolved_index;
    SharedCoreCommunication &_engine;
    // event reception
    Mailbox                           &_mail_box;
    allocator::region_ptr<EventBuffer> _event_buffer;
    router::memh<Event>                _router;
    // event flush. The pool is declared BEFORE every pipe that draws from it: members are
    // destroyed in reverse order, so each pipe releases its segments into a pool that is still
    // alive. One pool per core -- a segment a receive pass has consumed is the one the next
    // push grows into, whichever of this core's pipes needs it.
    VirtualPipe::pool_type _pipe_pool;
    PipeMap                _pipes;
    // This core's own slot of `_pipes`: where a same-core push lands, walked in place by
    // `__receive__` up to a fence taken at the top of the pass (`segmented_pipe::fence`).
    VirtualPipe &_self_pipe;
    // The outbound pipe of every logical `CoreId`, resolved ONCE at construction: `__getPipe__`
    // is one indexed load off `this` instead of the chain it used to be — the engine's core set,
    // its dense-index table, `_pipes`'s data pointer, then the pipe — four dependent loads on
    // every push from the user's TU, measured as the longest dependency chain of the enqueue
    // path (qb-vs-others pass-cost probe, QB-182). Non-member ids alias what `resolve()` gave
    // them before (index 0), so a misaddressed event still routes-and-drops exactly as it did.
    // 2 KB per core, at the tail of the object so the hot members above keep their lines.
    std::array<VirtualPipe *, MaxCores> _pipe_of_core{};
    // The outbound pipes to OTHER cores, in `_pipes` order: what `__flush_all__` scans on every
    // pass. `_pipes` itself keeps the self slot so its index stays the dense core index.
    std::vector<VirtualPipe *> _peer_pipes;
    // actors management
    AvailableIdList _ids;
    ActorMap        _actors;
    ActorMap        _service_actors;
    std::size_t     _actor_count = 0; ///< live actors across both registry banks
    CallbackMap     _actor_callbacks;
    /**
     * @brief Flat, cache-friendly snapshot of registered callbacks.
     * @details
     * Maintained in sync with `_actor_callbacks`, which holds each entry's position here: a
     * removal moves the last entry into the removed one's place, found by id, never by a search
     * (`detail::erase_ticking`, Huly QB-1284). Each entry pairs the callback pointer (owned by the
     * actor instance) with the actor itself and its id, so the workflow loop can skip
     * the callback of an actor that was killed earlier in the *same* dispatch pass by
     * reading `actor->is_alive()` -- `Actor::kill()` is the only writer of that flag,
     * and the object is guaranteed to outlive the pass (destruction is deferred to the
     * reap phase). Consistent with the event-kill path, which skips the whole callback
     * phase via `_actor_to_remove`.
     */
    struct CallbackEntry {
        ICallback   *cb;
        Actor const *actor;
        ActorId      id;
    };
    allocator::detail::region_stack<CallbackEntry> _callback_list;
    RemoveActorList                                _actor_to_remove;
    /**
     * @brief Scratch buffer the reap loop drains `_actor_to_remove` into.
     * @details
     * `removeActor()` destroys the actor, which runs arbitrary user code (its destructor,
     * and any referenced actor it owns). That code may `kill()` a *different* actor, which
     * re-enters `killActor()` → `_actor_to_remove.push_back()`. Iterating `_actor_to_remove`
     * directly therefore mutates the container mid-iteration: a growth reallocation of the
     * vector moves every element and invalidates every live iterator, and even where the
     * iterator survives, an id landing behind the cursor is silently dropped by the
     * subsequent `clear()`, leaving a `!is_alive()` actor in `_actors` forever so the core
     * never terminates. Neither half depends on the build mode. The reap (`__reap__`) swaps into
     * this buffer instead and repeats until no new kill appears. A member, so its capacity is kept
     * from one reap to the next.
     */
    RemoveActorList _actor_remove_batch;

    // --- Asynchronous actor initialization (the *Activating* phase) ----------
    //
    // An `onInit()` that performs a `co_await` suspends; the actor is then *Activating* until its coroutine resumes to
    // completion. While Activating: its suspended `onInit()` frame is owned here (kept alive across the await, so the
    // actor object safely outlives a `co_await` — deferred destroy); inbound unicast *business* events are byte-copied
    // into `stash` and replayed FIFO once it becomes active (the dispatch gate in `__receive_events__`); an activation
    // deadline bounds the window (mutual-init deadlock-proof).
    //
    // The dispatch gate's oracle is membership in THIS table (`__is_activating__`), NOT `Actor::is_active()` — the two
    // agree on `_activated` but the gate never reads `_alive`, and it DEFERS rather than withholds. `is_active()` gates
    // the two lookups (`findActor`, `isActorAlive`); `getService` gates on nothing at all. Three things bypass the
    // gate: broadcasts, any `KillEvent` (an Activating actor stays killable), and the reply to a `qb::ask` this actor
    // issued from its own `onInit()` (stashing it would deadlock the init on its own reply). Full inventory:
    // `qb::Actor::is_active()`. The common case — `onInit()` completes synchronously (no `co_await`) — never enters
    // this map: it is the `empty()`-guarded slow path, mirroring the `_actor_to_remove` fast-path discipline so
    // non-async actors pay nothing.
    static constexpr std::uint64_t kStashOverflowed = 1; ///< the deadline a stash overflow writes: no clock gives it
    struct Activation {
        qb::io::async::task<bool>             init;                ///< owns the suspended onInit frame
        std::uint64_t                         deadline_ns = 0;     ///< monotonic deadline, `qb::detail::mono_nanos()` (0 = none)
        bool                                  cancelling  = false; ///< deadline fired → scope cancelled, awaiting unwind
        bool                                  dying       = false; ///< killed with a suspended frame
        std::vector<std::vector<EventBucket>> stash;               ///< FIFO of byte-copied inbound unicast events
        /// The `ready_async` waiters on this activation (Huly QB-62): intrusive nodes living in the waiting coroutines'
        /// frames, fired -- unlinked first -- by whichever path ends the activation (`__fire_activation_waiters__`), else
        /// unlinked by the destructor. A node names what points at it, and a move re-names the first one's: a frame that
        /// dies takes its node out of the list at any instant, while the activation is in `_activating` as while the pass
        /// or the teardown that ends it holds it apart and runs user code (Huly QB-1284).
        detail::activation_waiter *waiters = nullptr;
        [[nodiscard]] bool
        overflowed() const noexcept {
            return deadline_ns == kStashOverflowed; // its stash overflowed: it fails, whatever its onInit() returns
        }

        Activation(qb::io::async::task<bool> &&suspended, std::uint64_t const deadline) noexcept
            : init(std::move(suspended))
            , deadline_ns(deadline) {}
        Activation(Activation &&rhs) noexcept
            : init(std::move(rhs.init))
            , deadline_ns(rhs.deadline_ns)
            , cancelling(rhs.cancelling)
            , dying(rhs.dying)
            , stash(std::move(rhs.stash)) {
            take_waiters(rhs);
        }
        Activation &
        operator=(Activation &&rhs) noexcept {
            if (this != &rhs) {
                detach_waiters();
                init        = std::move(rhs.init);
                deadline_ns = rhs.deadline_ns;
                cancelling  = rhs.cancelling;
                dying       = rhs.dying;
                stash       = std::move(rhs.stash);
                take_waiters(rhs);
            }
            return *this;
        }
        Activation(const Activation &)            = delete;
        Activation &operator=(const Activation &) = delete;
        ~Activation() {
            detach_waiters();
        }
        /// Unlink every waiter WITHOUT firing it (a teardown that resumes nothing).
        void
        detach_waiters() noexcept {
            while (waiters != nullptr)
                waiters->unlink();
        }
        /// The list has one owner, and follows it: the first node hangs from this head now.
        void
        take_waiters(Activation &rhs) noexcept {
            waiters     = rhs.waiters;
            rhs.waiters = nullptr;
            if (waiters != nullptr)
                waiters->link = &waiters;
        }
    };
    detail::ordered_table<ActorId, Activation, 0> _activating; ///< in the order the activations began (Huly QB-1284)
    // The stopped cores some watch of this one is still to be answered for (`__on_core_stopping__`): cold. It stands here
    // to give the members below, which every pass reads, the offsets they were measured at.
    CoreIdBitSet _pending_stops;

public:
    /// Per-actor stash cap: the events an Activating actor holds; the next one fails its activation.
    static constexpr std::size_t kActivationStashCap = 4096u;
    /// Dead letters logged one by one before the log thins out to one line per power of two.
    static constexpr std::uint64_t kDeadLetterLogFirst = 16u;

    /**
     * @brief Activation deadline in nanoseconds — bounds a suspended `onInit()`.
     * @details An actor whose async `onInit()` does not complete within this window is failed
     *          and removed (its coroutine scope is cancelled so the frame unwinds). This makes
     *          mutual-init deadlocks impossible and clamps no-timeout in-init asks. Default 5 s.
     *          Set it (in ns) **before** `qb::Main::start()` to tune it (e.g. lower in tests).
     *          A `0` value disables the bound — not recommended, it removes the deadlock guard.
     */
    QB_ABI_ANCHOR static inline std::uint64_t activation_deadline_ns = 5ull * 1000u * 1000u * 1000u; // 5 s

private:
    // --- loop

    /**
     * @struct Metrics
     * @brief The core's event counters, cumulative since it started.
     * @details
     * Events received and sent and their sizes, counted where they happen and never cleared;
     * `Actor::getCoreStats()` copies them out (Huly QB-162). Until 3.3 they were per-pass counts
     * that a `reset()` zeroed at the end of every pass -- six counters a pass, and nothing
     * cumulative left to read -- and the io count among them was stored after every io pump. The
     * loop counts its own callbacks (`listener::total_events_processed()`). The park policy read
     * these too, as a sum compared with the previous pass's (a pass was idle when it stood still),
     * until Huly QB-257: the pass now judges idleness by what its phases returned -- the io turn's
     * count, the flush's and the receive's result -- which keeps the previous sum out of a register
     * the loop could not spare on MSVC, and the flush's attempt counter out of the event path.
     * The policy itself is keyed on TIME (`_idle_since` against the mailbox's idle-spin floor),
     * not on these counts: the 2.15–3.0 "spin credit" refilled from the previous pass's event
     * count parked a one-event-per-pass workload after two or three empty passes, so every hop
     * of a request/response paid an OS park + wake.
     */
    struct alignas(16) Metrics { // aligned for the pair every event adds to, its first two: one load, one store, off the core itself
        std::uint64_t _nb_event_received  = 0;
        std::uint64_t _nb_bucket_received = 0;
        std::uint64_t _nb_event_sent      = 0; ///< published into a peer's mailbox, by the flush or directly by `send`
        std::uint64_t _nb_bucket_sent     = 0;
    } _metrics;
    // --- the idle clock, in the CPU counter's ticks (Huly QB-251): when this core last found nothing
    // to do, 0 while busy. Stamped on the first idle pass after activity by the ORDERED counter read
    // that ends every idle pass (`__pace__`, `qb::detail::tsc_ticks_ordered`): a core with a non-zero latency
    // parks (`Mailbox::wait()`) once a reading is `_idle_spin_ticks` past the stamp, and stays
    // parked-or-parking (no re-spin) until something arrives. A latency-0 core never parks
    // (`_idle_spin_ticks` stays all ones) and never uses the stamp, but takes the same read on each
    // idle pass: that read, and the floor `_poll_floor_ticks` holds between two of them, is what paces
    // its idle poll of the peer rings, measured in `__workflow_loop__` (an unpaced idle pass costs the
    // cross-core spin cells +25 %). Both floors are set once at loop entry, from the listener's
    // calibration of the counter (`kIdlePollFloorNs` is 0: one read). A busy pass reads neither the counter nor a clock.
    std::uint64_t _idle_since       = 0;
    std::uint64_t _poll_mark        = 0;                 ///< the ordered counter reading that ended the last idle pass
    std::uint64_t _poll_floor_ticks = 0;                 ///< the least interval between two such readings (the pacing floor)
    std::uint64_t _idle_spin_ticks  = ~std::uint64_t{0}; ///< the mailbox's idle-spin floor in ticks; all ones: never parks
    // --- the pass clock: `time()` is sampled at most ONCE per loop pass, and only when asked.
    // The loop used to read `qb::wall_now()` at the top of every pass, whether or not any
    // actor would call `time()` in it — one clock read (~20–30 ns, a vDSO/`QueryPerformance`
    // call either way) on a pass that can otherwise be under 100 ns. The sample is keyed on
    // `_loop_count`, so the first `time()` of a pass reads the clock and every later one in
    // the same pass returns that value; a pass nobody asks costs nothing. Pass 0 is the
    // construction + `onInit()` phase (`_loop_count` is 0 until the loop's first pass), so an
    // actor asking there gets a real present instant, shared by every actor on the core.
    // `mutable` because `time()` is const on a per-thread object: only the owning core thread
    // calls it, so there is no data race to protect.
    mutable std::uint64_t _nanotimer = 0; ///< `time()` for `_nanotimer_pass`
    mutable std::uint64_t _nanotimer_pass =
        ~std::uint64_t{0}; ///< `_loop_count` the sample belongs to; never equal to a real pass until sampled
    unsigned int _last_signal_generation =
        0; ///< `Main::_signal_generation` at this core's last signal scan (the pass compares a register copy of it with ONE relaxed
           ///< load); a newer value -- a signal, `Main::stop()` or ~Main's stop request -- sends the core to `__deliver_signals__`.
           ///< Starts at its engine's `Main::start()` reading (`detail::signal_mark`, Huly QB-364), as `_signal_seen` does.
    bool _stop_delivered = false; ///< One-way latch: whether this core has delivered the cooperative `stop_token`'s synthetic SIGINT (the token
                                  ///< cannot be un-requested).
    /// Monotonic count of event-loop passes; surfaced to callbacks via `qb::LoopEvent::iteration`.
    std::uint64_t _loop_count = 0;
    /// The request deadlines of this core (`ask`, `ask_stream::next()`, `ping`, `require` with a
    /// timeout), in the core's own clock -- no libev watcher, checked by the pass (Huly QB-189).
    detail::deadline_list _deadlines;
    /**
     * @brief Optional C++20 cancellation token wired from `qb::Main::_stop_source`.
     * @details
     * When a cancellation is requested (by `~Main()`, which then advances the
     * signal generation the pass reads), the next signal scan synthesises a
     * virtual `SIGINT`, providing a signal-free shutdown path that also works
     * on platforms without a POSIX signal mechanism. The pass never polls the
     * token itself (Huly QB-65).
     */
    qb::stop_token _stop_token;
    /// Per signal number, the `Main::_signal_raised` generation this core last delivered (Huly QB-65).
    /// Read only by the cold `__deliver_signals__`, and declared LAST so it moves no member the pass reads.
    std::array<unsigned int, Main::SignalSlots> _signal_seen{};
    // The cold counters of `Actor::getCoreStats()` (Huly QB-162), moved only on the backpressure paths -- the
    // flush's and a refused direct publication's (QB-356) -- and declared after everything the pass reads.
    std::uint64_t _nb_send_blocked  = 0; ///< publish attempts that found the destination's mailbox full
    std::uint64_t _nb_event_dropped = 0; ///< best-effort (QoS-0) events discarded on backpressure
    /// Per outbound pipe (dense core index): the peer's consumer index as this core's producer ring saw
    /// it the last time the flush found that peer's ring full, and how many refusals in a row found it
    /// unmoved -- the stall test of the backpressure rule (Huly QB-979). Sized by the constructor;
    /// `SIZE_MAX` and 0 until a first refusal. The top bit of the second says that the last wait for that
    /// peer was ended by the clock; once the peer has stopped, the second is 255, and the first what
    /// `__discard_rest__` left (Huly QB-1370).
    std::vector<std::size_t>  _peer_seen_read;
    std::vector<std::uint8_t> _peer_stalls;
    // This thread's io loop's lifetime count when the core was built (Huly QB-357): `getCoreStats().io_events` is the
    // count since, the loop outliving the core under `start(false)`. In the slot of the dead letters' total, which was
    // the sum of the array below and is now summed when asked: no member moved.
    std::uint64_t _io_events_base = 0;
    // The dead letters (Huly QB-163): counted by reason, and handed to the handler the core's
    // `CoreInitializer` installed, if any. Touched only when an event reaches no actor.
    std::array<std::uint64_t, DeadLetterReasons> _nb_dead_letters_by_reason{};
    // Where a handler's exception stopped the core, for `~VirtualCore`. `_rx_len`: the buckets of the mailbox
    // batch `_event_buffer` holds while it is being routed, 0 between batches (two stores per batch). `_rx_done`:
    // the buckets of the interrupted run -- that batch's, or the self pipe's when `_rx_len` is 0 -- up to the end
    // of the event whose handler threw, else 0 (`__receive_events__`). Down here with the cold counters, not
    // beside `_event_buffer`: placed there it shifted every hot member behind it by 8 bytes.
    std::uint32_t     _rx_len  = 0;
    std::uint32_t     _rx_done = 0;
    DeadLetterHandler _dead_letter_handler;
    // Pass timing (Huly QB-165): chosen once, at thread start, from `CoreInitializer::setPassTiming`;
    // only the timed instantiation of the loop touches the recorder.
    bool                   _pass_timing = false;
    detail::TimingRecorder _pass_recorder;
    // Death watch (Huly QB-51). `_watchers_of`: who watches each actor of this core, from any core, as they registered. `_watching`: the
    // watches each actor of this core holds open, on any core, as it opened them -- one per watch, closed by its one answer, by `unwatch()`
    // or by the watcher's removal; each found by its two ids (QB-1284). Touched by the watch calls, the control events and a removal.
    detail::watcher_table<ActorId, std::uint64_t, qb::unordered_map, std::uint64_t> _watchers_of;
    detail::open_watches<ActorId, std::uint64_t, qb::unordered_map>                 _watching;
    std::uint64_t _watch_tickets = 0;     ///< the last ticket a watch of this core got
    bool          _tearing_down  = false; ///< terminal teardown refuses new actors
    /// The tick phase's snapshot of `_callback_list` (Huly QB-257): a tick handler may register or
    /// unregister actors during the dispatch (`addRefActor`), so the dispatch walks a copy. A member rather
    /// than the `thread_local` it was in the loop, whose guard and destructor registration were a TLS derivation
    /// in the pass's loop body; a region vector as that was (QB-1012). Touched by ticking cores only.
    allocator::region_vector<CallbackEntry>  _callback_snapshot;
    mutable std::uint64_t                    _mono_sample      = 0;                 ///< `_nanotimer`'s monotonic twin (Huly QB-1199)
    mutable std::uint64_t                    _mono_sample_pass = ~std::uint64_t{0}; ///< its `_loop_count`; only an asking pass reads them
    allocator::region_vector<ActorId>        _init_done;           ///< the pump's: the activations it completes, no other core of the thread's
    void const                              *_ticking   = nullptr; ///< the entry of `_callback_snapshot` whose callback runs or ran last
    CallbackEntry const                     *_ticks_end = nullptr; ///< where the tick phase stops: at its first entry from a kill on
    std::uint64_t                            _others    = 0;       ///< `core_runs_t::others`
    qb::io::async::detail::core_runs_t const _runs{
        &_metrics._nb_event_received, &_loop_count, &_others, &_ticking, &Event::__core_scope__.reached
    };
    /// A kill whose actor's cancellation hooks run, on `Actor::kill()`'s stack; it is queued once they have run.
    struct killing {
        ActorId        id;
        killing const *outer;
    };
    killing const *_killing = nullptr; ///< the innermost of them
    /// Armed while a message of the death watch is owed to a pipe that could not grow (`__retry_later__`).
    detail::request_deadline _watch_retry;
    bool                     _pending_withdrawals = false; ///< a watch of `_watching` has the ticket 0: withdrawn, its core not told
    // !Members

    /// What it is refused fails the start (`Main::start_thread`).
    VirtualCore(CoreId id, SharedCoreCommunication &engine);
    ~VirtualCore() noexcept;

    /**
     * @brief Install a cancellation token for this VirtualCore.
     * @param token The `qb::stop_token` produced by the owning `Main`
     *              instance's `qb::stop_source`.
     * @details Must be called by the worker thread function before entering
     *          `__workflow__`. The token is read by the signal scan, when the signal generation moves.
     */
    void __set_stop_token__(qb::stop_token token) noexcept;

    /*!
     * @brief Generate a new actor ID
     * @return Newly generated actor ID for use within this core
     */
    /// An invalid id when there is no slot, or no memory for one: nothing is reserved then.
    [[nodiscard]] ActorId __generate_id__() noexcept;
    /// The same for a service of this tag.
    [[nodiscard]] ActorId __generate_service_id__(ServiceId tag) noexcept;

    // Event Management
#ifdef QB_WITH_LOGGING
    // Formatting only: the caller owns the single level check and its log metadata.
    template <typename _Event, typename _Actor>
    static void __write_subscription_log__(_Actor &actor, char const *file, char const *function, std::uint32_t line) noexcept;
#endif
    template <typename _Event, typename _Actor>
    void registerEvent(_Actor &actor);
    template <typename _Event, typename _Actor>
    void unregisterEvent(_Actor &actor) noexcept;
    void unregisterEvents(ActorId id) const noexcept;
    /*!
     * @brief Get or create a pipe to a specific core
     * @param core Target core ID
     * @return Reference to the virtual pipe for communication with the target core
     */
    [[nodiscard]] VirtualPipe &__getPipe__(CoreId core) noexcept;
    /// One outbound pipe per core, every one drawing from this core's segment pool.
    [[nodiscard]] static PipeMap __make_pipes__(VirtualPipe::pool_type &pool, std::size_t nb_core);
    /**
     * @brief Dispatch a contiguous batch of events from a raw bucket buffer.
     * @param events A `std::span` view of the event buckets to route.
     * @details Accepts a `std::span` rather than a raw pointer + size pair
     *          (C++20) so call sites benefit from bounds-aware
     *          construction and aggregate iteration without any runtime cost.
     */
    void __receive_events__(std::span<EventBucket> events);
    //! The pass's receive: the same-core pipe up to its fence, then every peer ring. True when it routed
    //! anything -- the pass's evidence of work, with the flush's and the io turn's (Huly QB-257).
    bool __receive__();
    bool __flush_all__() noexcept;
    //! The drain behind `__flush_all__`: every non-empty outbound pipe published run by run,
    //! with the backoff and the events wider than the ring. Out of line and only entered when
    //! the inline scan found a pipe holding events.
    bool __flush_pipes__() noexcept;
    //! The flush's question on backpressure (Huly QB-979): inbound work -- a peer's ring, the
    //! self pipe, the io loop -- that this pass would run if the flush gave it back now.
    [[nodiscard]] bool __has_inbound_work__() const noexcept;
    //! What becomes of an event its destination's full ring refused: `settled`, published or dropped, and the walk moves past
    //! it; `kept` at its pipe's head, and the pass is given back; `discard`, with all that is left behind it.
    enum class Refusal : std::uint8_t { settled, kept, discard };
    //! The refused event of a flush (Huly QB-979): the blocked count, the stopped core, the QoS-0 drop, the stall test,
    //! the bounded backoff and the partial bails -- the cold half of `__flush_pipes__`, out of line.
    [[nodiscard]] QB_NOINLINE QB_COLD Refusal __refused__(Event &event, std::size_t pipe_idx) noexcept;
    //! An event wider than any mailbox ring: a CRIT line, an `oversize` dead letter, its destructor. Returns its width.
    [[nodiscard]] QB_NOINLINE QB_COLD std::size_t __drop_oversize__(Event &event) noexcept;
    //! What is queued for a core that has stopped (Huly QB-1370): `peer_stopped` dead letters, destroyed, as many as a pass takes.
    QB_NOINLINE QB_COLD void __discard_rest__(std::size_t pipe_idx) noexcept;
    //! Shutdown residual drain helper: dispose the events queued in this core's outbound
    //! pipes whose destination core has already left __workflow__ (published its "stopped"
    //! flag) and will never drain its mailbox again — those events can never be delivered, so
    //! free their non-trivial QoS-2 payloads via the global disposer registry. Pipes to
    //! still-live (backpressured) peers are left untouched for retry. Returns true if any
    //! non-empty pipe still targets a live core. Shutdown path only.
    [[nodiscard]] bool __dispose_residual_to_stopped_cores__() noexcept;
    //! Event Management

    // Workflow
    bool __init__(std::span<unsigned const> cpus);
    bool __init__actors__();
    void __workflow__();
    /// The core's loop and its residual drain. `__workflow__` picks the instantiation once (Huly
    /// QB-165): the untimed one is the loop every core ran before; the timing exists only in the other.
    template <bool _Timed>
    void __workflow_loop__();
    /// The idle pass's pacing read (Huly QB-251): the ordered CPU counter, re-read until `_poll_floor_ticks`
    /// have passed since the reading that ended the previous idle pass. Returns the reading, the idle stamp's unit.
    [[nodiscard]] std::uint64_t __pace__() noexcept;
    /// The tick phase (`qb::ICallback`), out of the pass's loop (Huly QB-257): one `LoopEvent`, the snapshot,
    /// the dispatch. True when a tick killed an actor. Not inlined: that is the point.
    [[nodiscard]] QB_NOINLINE bool __tick__();
    /// The reap of `_actor_to_remove`, out of the pass's loop: true once the last actor is gone. The batch is walked by index:
    /// an actor admitted by a destructor may move its storage.
    [[nodiscard]] QB_NOINLINE QB_COLD bool __reap__() noexcept;
    //! Workflow

    // Actor Management
    /*!
     * @brief Initialize a new actor
     * @param actor Actor to initialize
     * @param doInit Whether to call the actor's init method
     * @pre appendActor has verified the actor's reserved identity, which is immutable.
     * @return True if initialization succeeded or is pending, false if it failed; refused the memory of its frame or of its
     *         activation, it failed.
     */
    [[nodiscard]] bool initActor(Actor &actor, bool doInit) noexcept;
    /*!
     * @brief Add an actor to the core
     * @param actor Actor to add
     * @param reserved_id Exact reservation owned by the caller's guard through this call
     * @param doInit Whether to call the actor's init method
     * @return True if the actor was added, false if addition failed
     */
    [[nodiscard]] bool appendActor(std::unique_ptr<Actor> actor, ActorId reserved_id, bool doInit = false) noexcept;
    /// Destroy an actor; `reason` is what its watchers are told (Huly QB-51).
    void removeActor(ActorId id, DownReason reason = DownReason::killed) noexcept;
    // Called only for an activating id; false defers teardown until its init frame completes.
    /// The deferral is a mark in the activation itself, so that it asks for no memory.
    [[nodiscard]] QB_NOINLINE bool __prepare_activating_removal__(ActorId id) noexcept;

    // --- Asynchronous initialization driver (the *Activating* phase) ---------
    /// Outcome of driving an actor's `onInit()` coroutine once.
    enum class InitOutcome { ReadyTrue, ReadyFalse, Suspended };
    /**
     * @brief Drive `actor.onInit()` to its first `co_await` (or to completion).
     * @details Resumes the freshly created coroutine exactly once (`task`'s
     *          `initial_suspend` is `suspend_always`). If it completed synchronously
     *          (the common case) reports `ReadyTrue`/`ReadyFalse` and the caller frees
     *          the frame; if it suspended on a `co_await` reports `Suspended` and the
     *          caller hands the still-live frame to `__begin_activation__`. An uncaught
     *          exception is reported as `ReadyFalse` (init failure).
     */
    [[nodiscard]] InitOutcome __drive_init__(Actor &actor, qb::io::async::task<bool> &init) noexcept;
    /// Move a suspended `onInit()` frame into the Activating set (+arm deadline, flip phase). Refused its entry, it throws with
    /// the frame still the caller's.
    void __begin_activation__(Actor &actor, qb::io::async::task<bool> &&init);
    /// True iff `id` is currently Activating (or dying with a still-live onInit frame).
    [[nodiscard]] bool __is_activating__(ActorId id) const noexcept;
    /// True iff `id`'s `onInit()` has not completed: it runs right now (driven by `__drive_init__`) or it is
    /// suspended (Activating). What refuses a self-ask (Huly QB-1100): its handlers cannot answer it before.
    [[nodiscard]] bool __in_init__(ActorId id) const noexcept;
    /// What `is_actor_alive_or_activating()` asks of an actor that is not active yet (Huly QB-1284). An id, or a
    /// service address, whose actor is being added -- under construction, or in the first run of its `onInit()`: it
    /// is in no bank until that returns -- and was not killed there, nor failed.
    [[nodiscard]] bool __in_admission__(ActorId id) const noexcept;
    /// The same of a suspended `onInit()`: it runs still, or returned `true`, and nothing has failed the activation.
    [[nodiscard]] bool                __may_activate__(ActorId id) noexcept;
    [[nodiscard]] QB_NOINLINE QB_COLD qb::duration __activation_park_cap__(qb::duration cap) const noexcept;
    /// Byte-copy a gated inbound unicast event into the destination actor's FIFO stash.
    /// @return true if the event was taken into the stash (ownership transferred — the caller must
    ///         NOT dispose the original); false if it was dropped (cap overflow, or no memory for it) and the caller
    ///         must `_router.dispose()` the original to free a non-trivial payload.
    /// Out of line on purpose: since its overflow log became a `__dead_letter__` call (Huly QB-163)
    /// it is small enough for MSVC to inline into `__receive_events__`, whose loop then spilled its
    /// index to the stack -- a load and a store per event received (+3 % on the one-core big cell
    /// and on the pass-cost probe, measured).
    [[nodiscard]] QB_NOINLINE bool __stash_event__(ActorId dest, Event *event) noexcept;
    /// The ONE path of an event that reaches no actor (Huly QB-163): count it by reason, log it
    /// -- the first 16 of the core, then at powers of two -- and hand its metadata to the
    /// installed `DeadLetterHandler`. Cold and OUT OF LINE -- inlined into the receive loop's
    /// not-found branch, its handler call, try/catch and log gave that loop a 376-byte frame and
    /// its spills: +3..6 % on the one-core pass and push probes (measured). The caller disposes.
    QB_NOINLINE QB_COLD void __dead_letter__(Event const &event, DeadLetterReason reason) noexcept;
    /// Why a unicast found no handler: `unhandled` when a live actor holds the destination id,
    /// `not_found` otherwise (never existed, removed, or killed earlier in the pass).
    [[nodiscard]] QB_NOINLINE QB_COLD DeadLetterReason __undelivered_reason__(ActorId dest) const noexcept;
    /// Every dead letter of this core, all reasons: the sum `CoreStats::dead_letters` is documented as.
    [[nodiscard]] QB_NOINLINE QB_COLD std::uint64_t __dead_letter_count__() const noexcept;
    /// Send the request of a watch just opened, or its answer when no core can hold the target; what is thrown leaves the open
    /// watch to the caller to close.
    void __post_watch__(ActorId watcher, ActorId target, std::uint64_t ticket);
    void __retry_later__() noexcept;
    void __retry_watches__() noexcept;
    bool __post_down__(ActorId watcher, ActorId target, DownReason reason, std::uint64_t ticket) noexcept;
    bool __withdraw__(ActorId watcher, ActorId target, std::uint64_t &ticket) noexcept;
    void __finish_withdrawals__() noexcept;
    /// Death watch (Huly QB-51), on the watcher's core: open the watch -- one record, answered once
    /// -- and register it with the target's core, directly when it is this one and by a
    /// `detail::WatchRequest` otherwise; answer it at once when no core can hold the target. Refused its memory, it throws and
    /// the watch is not open.
    QB_NOINLINE QB_COLD void __watch__(ActorId watcher, ActorId target);
    /// Close a watch `__watch__` opened and withdraw it from the target's core; a no-op for a
    /// watch not open (never opened, or answered already).
    QB_NOINLINE QB_COLD void __unwatch__(ActorId watcher, ActorId target) noexcept;
    /// On the target's core: register the watch, or answer it (`DownReason::unknown`) when no actor
    /// holds `target`. Refused its memory, it throws: to `watch()` on the same core; from a request of another core, out of the
    /// dispatch, as any handler.
    QB_NOINLINE QB_COLD void __register_watch__(ActorId target, ActorId watcher, std::uint64_t ticket);
    /// On the target's core: forget `watcher`.
    QB_NOINLINE QB_COLD void __unregister_watch__(ActorId target, ActorId watcher) noexcept;
    /// On the watcher's core: the answer to a watch (`detail::WatchDown`) -- close the watch and
    /// deliver its `DownEvent`, or drop the answer when that watch is not open any more.
    QB_NOINLINE QB_COLD void __on_watch_down__(ActorId watcher, ActorId target, DownReason reason, std::uint64_t ticket);
    /// On every core still running: `core` has stopped -- answer the watches still open on it.
    QB_NOINLINE QB_COLD void __on_core_stopping__(CoreId core);
    /// After a core's thread is done with it -- the core marked stopped, then destroyed with its
    /// actors, whatever ended it: a normal stop, a failed start, an exception that unwound it --
    /// tell the cores still running that watched one of its actors (`detail::CoreStopping`).
    /// Static: it runs after the core object is gone (`Main::start_thread`).
    QB_NOINLINE QB_COLD static void __announce_stop__(SharedCoreCommunication &engine, CoreId index) noexcept;
    /// Whether an event is one of the death watch's control events -- never a dead letter.
    [[nodiscard]] static bool __is_watch_control__(EventId id) noexcept;
    /// `removeActor`'s death-watch half, after the destructor: tell the watchers of `id` it is gone,
    /// and withdraw the watches `id` itself held.
    QB_NOINLINE QB_COLD void __on_actor_down__(ActorId id, DownReason reason) noexcept;
    /// Fire -- unlinked first -- every `ready_async` waiter of `act` with the outcome `ok`.
    static void __fire_activation_waiters__(Activation &act, bool ok) noexcept;
    /// Per-iteration pump: complete finished inits, replay stashes, enforce deadlines.
    void __pump_activations__();
    /// The pump's cold half: a deadline is reached, or a stash overflowed. Cancels those activations and collects again.
    QB_NOINLINE QB_COLD void __expire_activations__(std::uint64_t now);
    /// Cold (the signal generation moved): one `SignalEvent` per signal raised since this core's last
    /// scan, in ascending signum order, and the cooperative stop's synthetic SIGINT once. Returns the
    /// generation scanned, for the pass's register copy.
    QB_NOINLINE QB_COLD unsigned int __deliver_signals__();
    //! Actor Management

private:
    /*!
     * @brief Create and add a new actor to this core
     * @tparam _Actor Type of actor to create
     * @tparam _Init Types of initialization parameters
     * @param init Parameters for actor initialization
     * @return Pointer to the newly created actor or nullptr if creation failed
     */
    template <typename _Actor, typename... _Init>
    [[nodiscard]] _Actor *addReferencedActor(_Init &&...init);
    /*!
     * @brief Get a service actor of specified type
     * @tparam _ServiceActor Type of service actor to get
     * @return Pointer to the service actor or nullptr if not found
     * @details **The one lookup on this core that is NOT phase-gated**, deliberately: it
     *          consults neither `is_active()` nor `is_alive()`, so it resolves a service
     *          whose async `onInit()` is still in flight (*Activating*) and one that has
     *          been killed but not yet reaped. That is what lets a service look itself or
     *          a peer up from inside its own `onInit()`. Contrast `findActor()` below,
     *          which withholds both. Rationale at the definition; inventory of every
     *          phase-gated and non-gated surface in the table on `qb::Actor::is_active()`.
     *          Backs `qb::Actor::getService<T>()`.
     */
    template <typename _ServiceActor>
    [[nodiscard]] _ServiceActor *getService() const noexcept;

    /*!
     * @brief Safely resolve an `ActorId` to an **active** actor pointer on this core.
     * @tparam _Actor Expected dynamic type of the resolved actor.
     * @param id The actor identifier to look up.
     * @return Pointer to the actor if `id` matches an `is_active()` actor of the expected
     *         type on this core, `nullptr` otherwise.
     * @details Phase-gated on `is_active()`, not merely on `is_alive()`: `nullptr` while the
     *          target's async `onInit()` is still in flight (*Activating*), after a failed
     *          init, and once it has been killed — so a caller never observes a
     *          half-initialized actor. For the sync-init majority `is_active() ==
     *          is_alive()` and this is indistinguishable from a plain liveness check.
     *          Backs `qb::ActorHandle<T>::get()` (alias `RefActorHandle`).
     */
    template <typename _Actor>
    [[nodiscard]] _Actor *findActor(ActorId id) const noexcept;

    /*!
     * @brief Untyped, phase-aware liveness query for an `ActorId` on this core.
     * @param id The actor identifier to test.
     * @return true iff `id` names an actor that is alive **and** active (its `onInit()` has
     *         completed) on this VirtualCore.
     * @details Exact instance IDs use the dense registry and never follow a reused slot.
     *          A logical service address tests the current service incarnation with the same
     *          active/alive phase gate. Unlike this query, `findActor<T>()` requires an instance.
     *          It exists for bookkeeping that holds bare ids — a subscriber list, a routing
     *          table — and needs to drop entries whose actor has been destroyed. The framework
     *          does the same thing for its own subscription map in `removeActor()`
     *          (`unregisterEvents`), but a user-space mirror of that map has no such hook.
     *          Backs `Actor::is_actor_alive()`.
     */
    [[nodiscard]] bool isActorAlive(ActorId id) const noexcept;

    /// Asks for no memory: both queues have room for every actor admitted (`__reserve_removals__`).
    void killActor(ActorId id) noexcept;
    /**
     * @brief The registry lookup: the actor registered on THIS core under exactly `id`.
     * @return The actor, or `nullptr` for an empty slot, a sid past the high-water mark, or
     *         an id whose core index is not this core's (the slot is keyed by sid alone, so
     *         the compare is what keeps a foreign id from resolving to a local actor).
     * @details Phase-blind: hands back Activating and killed-not-yet-reaped actors alike.
     *          The phase gates live in the callers (`findActor`, `isActorAlive`).
     */
    [[nodiscard]] QB_MSVC_FORCEINLINE Actor *
    __actor_slot__(ActorId const id) const noexcept {
        // One compare picks the bank: every slot above the band marker reads the service bank by its tag. The
        // broadcast slot lands on tag 0xFFFF, past every service row (tags stop at 0xFFFE), and misses; the hit
        // compares the complete identity anyway. MSVC 19.51 stopped inlining this lookup once it chose a bank (24
        // instructions and a call per lookup, twice per removal, Huly QB-970): forced, as before the split.
        const ActorSlotId slot    = id.slot();
        const bool        service = slot > ActorId::ServiceBand;
        auto const       &bank    = service ? _service_actors : _actors;
        const std::size_t index   = service ? static_cast<ServiceId>(slot) : slot;
        if (index >= bank.size())
            return nullptr;
        Actor *const raw = bank[index].get();
        return (raw != nullptr && raw->id() == id) ? raw : nullptr;
    }

    [[nodiscard]] Actor *
    __service_slot__(ActorId const address) const noexcept {
        if (!address.is_service_address() || address.index() != _index)
            return nullptr;
        const std::size_t tag = address.service_tag();
        return tag < _service_actors.size() ? _service_actors[tag].get() : nullptr;
    }

    [[nodiscard]] ActorId __resolve_destination__(ActorId id) const noexcept;
    void                  __reserve_removals__(std::size_t count);
    void                  __prepare_actor_slot__(ActorId id);
    void                  __install_id_pool__(detail::ActorIdPool &pool);

    template <typename _Actor>
    void registerCallback(_Actor &actor);
    void __unregisterCallback(ActorId id) noexcept;
    void unregisterCallback(ActorId id) noexcept;

private:
    // Event Api
    /*!
     * @brief Get a proxy pipe between two actors
     * @param dest Destination actor ID
     * @param source Source actor ID
     * @return Pipe connecting the source and destination actors
     */
    [[nodiscard]] Pipe getProxyPipe(ActorId dest, ActorId source) noexcept;
    /*!
     * @brief Attempt to send an event immediately
     * @param event Event to send
     * @return true if the event was sent successfully, false otherwise
     */
    [[nodiscard]] bool try_send(Event const &event) const noexcept;
    //! Sends a copy of `event`: one that a pipe or a mailbox holds, or one of 65 535 buckets at most (`event_wire::buckets`).
    void send(Event const &event) noexcept;
    /// `send`'s cold half (Huly QB-356): the event its direct publication did not place -- refused by a full
    /// mailbox, which counts one blocked attempt, or an `alive` original never offered -- goes to the pipe.
    QB_NOINLINE QB_COLD void __send_unpublished__(Event const &event) noexcept;
    /// `send<E>`'s cold half (Huly QB-356): the direct publication a full mailbox refused, one blocked attempt;
    /// the event stays queued at the pipe's tail. Out of line: inline, MSVC laid the increment between the
    /// published path and the epilogue, a taken jump on every cross-core `send<E>`.
    QB_NOINLINE QB_COLD void __send_blocked__() noexcept;
    /*!
     * @brief Push a copy of an event to the event queue
     * @param event Event to push: one that a pipe or a mailbox holds, or one of 65 535 buckets at most (`event_wire::buckets`)
     * @return Reference to the pushed event in the queue
     */
    Event &push(Event const &event) noexcept;
    void   reply(Event &event) noexcept;
    // Keep local allocation and copy register pressure out of remote replies.
    QB_NOINLINE void reply_local(Event &event) noexcept;
    // Keep the mailbox transaction's register pressure out of same-core replies.
    QB_NOINLINE void reply_remote(Event &event) noexcept;
    void             forward(ActorId dest, Event &event) noexcept;
    // Keep remote publication's register pressure out of same-core forwarding.
    QB_NOINLINE void forward_remote(ActorId dest, Event &event) noexcept;
    //! The push-family answers (Huly QB-976): reply()/forward() with push's ordering -- the copy goes into
    //! the outbound pipe behind everything this core queued to the destination, same core and cross-core alike.
    void push_reply(Event &event) noexcept;
    void push_forward(ActorId dest, Event &event) noexcept;

    template <typename T>
    static inline void fill_event(T &data, ActorId dest, ActorId source) noexcept;
    template <typename T, typename... _Init>
    void send(ActorId dest, ActorId source, _Init &&...init) noexcept;
    template <typename T, typename... _Init>
    void broadcast(ActorId source, _Init &&...init) noexcept;
    /*!
     * @brief Build and push an event to the event queue
     * @tparam T Type of event to create
     * @tparam _Init Types of initialization parameters
     * @param dest Destination actor ID
     * @param source Source actor ID
     * @param init Parameters for event initialization
     * @return Reference to the created and pushed event
     */
    template <typename T, typename... _Init>
    T &push(ActorId dest, ActorId source, _Init &&...init) noexcept(!watch_message<T>);
    //! Event Api

public:
    VirtualCore() = delete;

    /*!
     * @brief Get the core's index.
     * @ingroup Engine
     * @return `CoreId` (unsigned short) representing the unique index of this VirtualCore.
     * @details This ID is assigned during engine initialization and is used in `ActorId` construction.
     */
    [[nodiscard]] CoreId getIndex() const noexcept;

    /*!
     * @brief Get the set of cores this VirtualCore is configured to communicate with.
     * @ingroup Engine
     * @return Const reference to a `CoreIdSet`.
     * @details This set typically includes all other VirtualCores in the system, allowing
     *          this core to send events to actors on those cores.
     */
    [[nodiscard]] const CoreIdSet &getCoreSet() const noexcept;

    /*!
     * @brief Get the current cached time for this VirtualCore's processing loop.
     * @ingroup Engine
     * @return `uint64_t` timestamp in nanoseconds since epoch.
     * @details
     * The clock is read at most once per iteration of the VirtualCore's main processing
     * loop — on the first call to `time()` in that iteration — and every later call in the
     * same iteration returns the same value. All actors running on this core during that
     * single iteration therefore see the same value from `Actor::time()` (which internally
     * calls this), and an iteration in which nobody asks reads no clock at all. It does not
     * update with true nanosecond precision *during* a single actor's event handling.
     * For a continuously updating high-precision clock, use `qb::wall_now()`.
     */
    [[nodiscard]] uint64_t time() const noexcept;

    /*!
     * @brief This core's cumulative counters, copied out -- what `Actor::getCoreStats()` returns.
     * @ingroup Engine
     * @return A `qb::CoreStats` snapshot. Call it from this core's own thread: the counters are
     *         plain integers the core writes as it runs.
     */
    [[nodiscard]] CoreStats getCoreStats() const noexcept;

private:
    // Dynamic admission records the reserved incarnation across nested user allocation hooks.
    ActorId              _factory_actor_id = ActorId::NotFound;
    detail::ActorIdPool *_ids_owner        = nullptr; ///< cold initializer ownership transfer at install/teardown
    void                 __rollback_failed_admission__(ActorId id) noexcept;
};
#ifdef QB_WITH_LOGGING
qb::io::log::stream &operator<<(qb::io::log::stream &os, qb::VirtualCore const &core);
#endif
std::ostream &operator<<(std::ostream &os, qb::VirtualCore const &core);

// ============================================================================================
// VirtualCore -- TEMPLATE BODIES.  TEMPLATES ONLY BELOW THIS LINE.
//
// Event routing, actor management and core communication: the definitions of the member
// templates declared in `class VirtualCore` above, plus the `ServiceActor<Tag>::ServiceIndex`
// static data member. They shipped as `core/VirtualCore.tpp` through 2.6.0 and moved here in
// 3.0 -- `.h` is now the only header extension in qb.
//
// The `.tpp` extension used to be the visible signal that ONLY TEMPLATES GO HERE. That signal
// is gone; the hazard it guarded is not. This header is reached by TWO disjoint populations --
// `Actor.cpp` (compiled once, into libqb-core.a) and every consumer TU that pulls an umbrella
// -- and the include guard stops the double inclusion only WITHIN one TU. It does nothing
// across TUs, and nothing at all between a consumer TU and the archive. Every definition below
// is a template, which gives it vague linkage; one non-template, non-`inline` definition added
// here is an instant duplicate symbol. `inline` is NOT the workaround -- it makes the link
// succeed and leaves N definitions of one entity in the program, the identity-duplication class
// this release spent a whole step fixing (see qb/utility/abi.h). Anything non-template belongs
// in VirtualCore.cpp.
// ============================================================================================

#ifdef QB_WITH_LOGGING
template <typename _Event, typename _Actor>
QB_NOINLINE void
VirtualCore::__write_subscription_log__(_Actor &actor, char const *file, char const *function, std::uint32_t line) noexcept {
    // Match QB_LOG_VERB's enabled expression without testing the level a second time.
    // Keep the typed id/name expressions here so a disabled log never evaluates them.
    (void) (nanolog::NanoLog()
            == (nanolog::NanoLogLine(nanolog::LogLevel::VERBOSE, file, function, line)
                << "Actor(" << actor.id() << ") subscribed to " << ActorProxy::getName<_Event>()));
}
#endif

template <typename _Event, typename _Actor>
#if defined(_MSC_VER)
QB_NOINLINE
#endif
    void
    VirtualCore::registerEvent(_Actor &actor) {
    // Never subscribe an actor that failed id allocation (service-id pool
    // exhausted -> __generate_id__ returned NotFound). Its constructor still
    // runs registerEvent for the default events, but appendActor() rejects it
    // and destroys it without unsubscribing; a subscription keyed by the
    // NotFound id would then dangle and route to freed memory if any event is
    // sent to a default/NotFound ActorId.
    if (unlikely(!actor.id().is_valid()))
        return;
#ifdef QB_WITH_LOGGING
    if (nanolog::is_logged(nanolog::LogLevel::VERBOSE))
        __write_subscription_log__<_Event>(actor, __FILE__, __func__, __LINE__);
#else
    QB_LOG_VERB("Actor(" << actor.id() << ") subscribed to " << ActorProxy::getName<_Event>());
#endif
    if constexpr (is_default_event<_Event>) {
        // The five default events dispatch through the actor registry (`qb::default_events_t`):
        // the subscription is the actor's own dispatch pointer, and the resolver the constructor
        // installed for `_Event` finds it by `sid`. Nothing to insert, nothing to remove later.
        actor._default_on[static_cast<std::size_t>(default_event_index<_Event>)] = &default_trampoline<_Actor, std::remove_cvref_t<_Event>>;
    } else {
        _router.subscribe<_Event>(actor);
    }
}

template <typename _Event, typename _Actor>
void
VirtualCore::unregisterEvent(_Actor &actor) noexcept {
    QB_LOG_VERB("Actor(" << actor.id() << ") unsubscribed to " << ActorProxy::getName<_Event>());
    if constexpr (is_default_event<_Event>)
        actor._default_on[static_cast<std::size_t>(default_event_index<_Event>)] = nullptr;
    else
        _router.unsubscribe<_Event>(actor);
}

template <typename _Actor, typename... _Init>
_Actor *
VirtualCore::addReferencedActor(_Init &&...init) {
    // Cancellation/frame/payload destructors can call back into an actor while this core is being destroyed. Refuse
    // admission before allocating or invoking a user constructor; no new frame may enter a dying scheduler.
    if (unlikely(_tearing_down))
        return nullptr;

    // Clear a factory promise before any nested allocation hook can create a child (QB-263): a dynamic child built
    // by a factory's allocator or constructor reserves its own incarnation, and the outer factory keeps its promise
    // until its own base constructor. Every admission owns its reservation before the user allocator/constructor runs.
    const ActorId previous_factory_id = _factory_actor_id;
    _factory_actor_id                 = ActorId::NotFound;
    ActorId admission_id              = ActorId::NotFound;
    struct AdmissionGuard {
        VirtualCore &core;
        ActorId     &id;
        ActorId      previous_factory_id;
        bool         admitted = false;
        ~AdmissionGuard() noexcept {
            if (!admitted && id.is_valid())
                core.__rollback_failed_admission__(id);
            core._factory_actor_id = previous_factory_id;
        }
    } guard{*this, admission_id, previous_factory_id};

    if constexpr (service_type<_Actor>) {
        // The tag comes from registerIndex<Tag>(), never ServiceIndex; 0 is a tag refused at registration (QB-1007).
        // A service already here, or one still being constructed, holds its tag's entry: the reservation is refused
        // before a duplicate's constructor could replace the live service's router entries.
        const ServiceId tag = Actor::registerIndex<detail::service_tag_t<_Actor>>();
        admission_id        = _ids.reserve_service(tag);
    } else {
        // Refused before constructing, not after its constructor ran, when the core has no slot left (QB-1014).
        admission_id = _ids.reserve_ordinary();
    }
    if (unlikely(!admission_id.is_valid())) {
        QB_LOG_CRIT("Error Cannot add Actor " << typeid(_Actor).name() << " on " << *this
                                              << ": its slot is unavailable (a service tag refused or already here, or no slot left)");
        return nullptr;
    }
    _factory_actor_id = admission_id;
    // The registry grows out of line, only past its high-water mark; the test stays inline (the call alone was
    // 23 instructions per admission on MSVC 19.51).
    if constexpr (service_type<_Actor>) {
        if (admission_id.service_tag() >= _service_actors.size()) [[unlikely]]
            __prepare_actor_slot__(admission_id);
    } else {
        if (admission_id.slot() >= _actors.size()) [[unlikely]]
            __prepare_actor_slot__(admission_id);
    }
    // The allocation customization point TActorFactory uses, so a user's qb::allocate_actor<_Actor> serves
    // engine-created and dynamically-added actors alike (PMR/pool support, 2.13).
    auto                   *raw_actor = qb::allocate_actor<_Actor>(std::forward<_Init>(init)...);
    std::unique_ptr<_Actor> actor_ptr(raw_actor);
    // The ActorProxy customization point: the same demangled name and typed id_type as factory-created actors.
    ActorProxy::setTypeInfo<_Actor>(*raw_actor);
    if (!appendActor(std::move(actor_ptr), admission_id, true))
        return nullptr;
    guard.admitted = true;
    return raw_actor;
}

template <typename _Actor>
_Actor *
VirtualCore::findActor(ActorId const id) const noexcept {
    if (!id.is_valid())
        return nullptr;
    Actor *raw = __actor_slot__(id);
    if (raw == nullptr)
        return nullptr;
    // Phase-aware: an actor whose async `onInit()` is still in flight (Activating) is NOT
    // yet handed out — a handle resolves it only once `is_active()`. For the sync-init
    // majority `is_active() == is_alive()`, so this is unchanged for them.
    if (!raw->is_active())
        return nullptr;
    // Fast path: id_type set by ActorProxy::setTypeInfo matches the requested type.
    if (raw->id_type == ActorProxy::getType<_Actor>())
        return static_cast<_Actor *>(raw);
    // Slow path: support downcasts to base classes derived from Actor.
    return dynamic_cast<_Actor *>(raw);
}

template <typename _ServiceActor>
_ServiceActor *
VirtualCore::getService() const noexcept {
    Actor *const raw = __service_slot__(ActorId::service_address(Actor::registerIndex<detail::service_tag_t<_ServiceActor>>(), _index));
    if (raw == nullptr) {
        QB_LOG_CRIT("Failed to get Service[" << typeid(_ServiceActor).name() << "]"
                                             << " in Core(" << _index << ")"
                                             << " : does not exist");
        return nullptr;
    }
    // NOTE: getService is intentionally NOT phase-gated — a service legitimately looks
    // itself (or a peer) up from inside its own `onInit()` (a common bootstrap pattern),
    // where the actor is mid-init by definition. The phase-aware handle path (`ActorHandle`
    // via `findActor`) is where Activating actors are withheld from external callers.
    //
    // Read that literally: the `return` below is the whole gate, and it gates nothing — no
    // `is_active()` (so an Activating service is handed out) and no `is_alive()` either (so
    // a service killed but not yet reaped is handed out too, until `removeActor` erases it
    // from `_actors`). Both are load-bearing for the bootstrap pattern — a service that
    // kills itself from a handler stays reachable for the rest of that turn — and both are
    // the caller's problem: what you get back may be mid-init or dying. Ask it (an event, or
    // `co_await qb::ask(...)`) rather than reading its state if that matters.
    return dynamic_cast<_ServiceActor *>(raw);
}

template <typename _Actor>
void
VirtualCore::registerCallback(_Actor &actor) {
    // Same guard as registerEvent: an actor that failed id allocation must not
    // leave a callback entry keyed by its NotFound id (it is about to be
    // destroyed by appendActor()). A killed actor ticks no more, one whose onInit() has yet to end included.
    if (unlikely(!actor.id().is_valid() || !actor.is_alive()))
        return;
    if (_callback_list.size() == _callback_list.capacity()) {
        if (_actor_callbacks.find(actor.id()) != _actor_callbacks.end())
            return;
        allocator::detail::region_reserve(_callback_list, _callback_list.size() + 1, ActorId::BroadcastSid);
    }
    auto [it, inserted] = _actor_callbacks.insert({actor.id(), _callback_list.size()}); // the place its entry takes below
    if (inserted) {
        // Maintain the flat snapshot for the workflow loop (2.6).
        // References first: a reference converts to a base with no null test, a pointer to a base that is not
        // the first does not (g++ -Wnonnull-compare on `std::addressof(actor)`).
        ICallback   &callback = actor;
        Actor const &base     = actor;
        _callback_list.push_back({std::addressof(callback), std::addressof(base), actor.id()});
    }
}

// Event API
template <typename T>
inline void
VirtualCore::fill_event(T &data, ActorId const dest, ActorId const source) noexcept {
    data.id     = detail::routing_safe_type_id<T>(); // == type_to_id<T>(), + the shadow guard
    data.dest   = dest;
    data.source = source;

    // C++20: use event_qos0_type and service_event_type concepts
    if constexpr (event_qos0_type<T>) {
        static_assert(std::is_trivially_destructible_v<T>, "EventQOS < 2 require to be trivially destructible");
    }

    if constexpr (service_event_type<T>) {
        data.forward = source;
        std::swap(data.id, data.service_event_id);
    }

    data.bucket_size = detail::event_wire::width_field(allocator::getItemSize<T, EventBucket>());
}

template <typename T, typename... _Init>
void
VirtualCore::send(ActorId const dest, ActorId const source, _Init &&...init) noexcept {
    router::ensure_disposer<Event, T>(); // no-op for the trivially-destructible events send requires
    auto                 &pipe        = __getPipe__(dest.index());
    constexpr std::size_t BUCKET_SIZE = allocator::getItemSize<T, EventBucket>();
    // Allocate raw + prepare + placement-new rather than a typed allocate: the bucket range
    // must be deterministic BEFORE the payload runs. See detail::prepare_event_storage.
    auto *const raw = pipe.allocate_back(BUCKET_SIZE);
    detail::prepare_event_storage(raw, BUCKET_SIZE * sizeof(EventBucket));
    auto &data = *(new (reinterpret_cast<T *>(raw)) T(std::forward<_Init>(init)...));

    fill_event(data, dest, source);

    // Delivered straight into the peer's ring: give the tail range back. Nothing was queued in
    // between, so this is the last allocation and `free_back` is exact. A `send` the ring could
    // not take stays queued at the tail, behind earlier pushes -- `send` is unordered, and
    // the flush delivers it with the rest, and counts it then; this path counts its own: the
    // publication, or the full mailbox it met (Huly QB-356), out of line so that the published
    // path runs straight into the epilogue.
    if (dest.index() != _index) {
        if (try_send(data)) {
            pipe.free_back(BUCKET_SIZE);
            ++_metrics._nb_event_sent;
            _metrics._nb_bucket_sent += BUCKET_SIZE;
        } else [[unlikely]] {
            __send_blocked__();
        }
    }
}

template <typename T, typename... _Init>
void
VirtualCore::broadcast(ActorId const source, _Init &&...init) noexcept {
    // Each core needs its OWN copy of the payload. Never `std::forward` the same
    // pack into more than one `send`: forwarding an rvalue moves it into the
    // first core's event and leaves every subsequent core constructing `T` from
    // moved-from arguments (e.g. an empty string). Pass the arguments as lvalues
    // so every `send` copy-constructs `T`.
    for (const auto it : _engine._core_set.raw())
        send<T>(BroadcastId(it), source, init...);
}

template <typename T, typename... _Init>
T &
VirtualCore::push(ActorId const dest, ActorId const source, _Init &&...init) noexcept(!watch_message<T>) {
    // THE enqueue funnel for Actor::push / to().push / reply / forward: guarantee this type can
    // be freed on any drop path even if no actor ever subscribes to it. See Pipe.h.
    router::ensure_disposer<Event, T>();
    auto                 &pipe        = __getPipe__(dest.index());
    constexpr std::size_t BUCKET_SIZE = allocator::getItemSize<T, EventBucket>();
    // Raw + prepare + placement-new, not pipe.allocate_back<T>(...) — see
    // detail::prepare_event_storage: the guard in SharedCoreCommunication::send scans this whole
    // range, so every byte the payload does not write must be deterministic.
    auto *const raw = pipe.allocate_back(BUCKET_SIZE);
    detail::prepare_event_storage(raw, BUCKET_SIZE * sizeof(EventBucket));
    auto &data = *(new (reinterpret_cast<T *>(raw)) T(std::forward<_Init>(init)...));

    fill_event(data, dest, source);

    return data;
}
//! Event Api

// Inline, not in VirtualCore.cpp: `push`/`send` above are templates instantiated in the USER'S
// translation unit, and this is the one non-template call they make per event. Out of line it
// was a call into the archive (plus CoreSet::resolve's, now in-class too) on every push --
// measured with perf on savina/counting, g++ 14 -O3, no LTO: ~3% of a dispatch-bound profile.
// The pass-time half of the flush: on the common pass every outbound pipe is empty, and the
// drain is a large function whose prologue, register saves and pipe walk were paid on every
// pass to find that out (6 % of a one-event pass, QB-182). Scan the peers inline -- nothing at
// all on a one-core engine -- and enter the drain only when a pipe holds events.
inline bool
VirtualCore::__flush_all__() noexcept {
    for (auto *const pipe : _peer_pipes)
        if (!pipe->empty())
            return __flush_pipes__();
    return false;
}

inline VirtualPipe &
VirtualCore::__getPipe__(CoreId const core) noexcept {
    // `CoreId` is 16 bits wide and `MaxCores` is 256: the bounds check keeps the same contract
    // `CoreSet::resolve` had (an out-of-range id aliases index 0, never an out-of-bounds read).
    return *_pipe_of_core[likely(core < MaxCores) ? core : 0];
}

// This private helper is inline where the complete VirtualCore is visible.
// Actor's public pipe wrappers are defined in Actor.h, including for direct-header consumers.
inline Pipe
VirtualCore::getProxyPipe(ActorId const dest, ActorId const source) noexcept {
    return {__getPipe__(dest.index()), dest, source};
}

template <typename Tag>
inline const ServiceId ServiceActor<Tag>::ServiceIndex = Actor::registerIndex<Tag>();

} // namespace qb

// ============================================================================================
// Actor -- TEMPLATE BODIES.  HAZARD: READ BEFORE ADDING ANYTHING BELOW THIS LINE.
//
// Event handling, actor creation and inter-actor communication: the definitions of the member
// templates declared by `qb::Actor`, `Actor::EventBuilder`, `qb::CoroContext` and
// `qb::ActorHandle<T>`, plus the two `qb::detail` coroutine wrappers. They shipped as
// `core/Actor.tpp` through 2.6.0 and moved here in 3.0 -- `.h` is now the only header
// extension in qb.
//
// THEY ARE HERE, AND NOT AT THE TAIL OF Actor.h, AND THAT IS STRUCTURAL. Sixteen of these
// bodies name `VirtualCore::` in a nested-name-specifier, which requires a COMPLETE
// qb::VirtualCore. VirtualCore.h includes Actor.h at its line 61, so an `#include
// "VirtualCore.h"` placed at Actor.h's tail is a guard no-op and the class is still
// incomplete there -- `incomplete type 'qb::VirtualCore' named in nested name specifier`.
// This header is the one that CLOSES the cycle, so this is the position, and the position is
// the whole point: the fix a `.tpp` was reaching for was never a file, it was an ordering.
//
// That failure is ENTRY-POINT DEPENDENT and this is the trap for anyone re-testing it: a TU
// entering through <qb/actor.h> compiles the broken arrangement clean. Only <qb/main.h>
// (-> Main.h -> ... -> VirtualCore.h -> Actor.h) sees it. A verification matrix without a
// main.h-first entry point passes a broken tree. qb_main_h.cpp in
// scripts/installed-entry-points is that entry point, and it LINKS rather than parsing,
// because -fsyntax-only and -c both pass on a template whose definition ships in no TU the
// consumer can see.
//
// TEMPLATES ONLY. Every definition below is a template, and that is the only thing keeping
// the program linkable. This header is reached by TWO disjoint populations:
//   * Actor.cpp includes VirtualCore.h      -> compiled once, into libqb-core.a
//   * qb/actor.h, qb/main.h, qb/patterns.h,
//     qb/core/patterns.h, and (since 3.0)
//     core/patterns/{discovery,supervisor}.h -> compiled in EVERY consumer TU
// The QB_CORE_H guard stops the double inclusion *within one TU*. It does nothing across TUs,
// and nothing at all between a consumer TU and the archive.
//
// Add ONE non-template function here and every consumer that includes an umbrella from two of
// its own TUs fails to link. Measured, on this file, with two consumer TUs + the archive:
//
//     namespace qb { int actor_tpp_helper(int x) { return x + 1; } }
//     ->  duplicate symbol 'qb::actor_tpp_helper(int)' in: t2.o / t1.o
//         ld: 1 duplicate symbols
//
// The structure has existed since 2019-02-26 and has never fired, purely because nobody has
// added a non-template. Through 2.6.0 the `.tpp` extension was the guard, and it was a social
// one; 3.0 retired the extension and this banner is what replaces it. The hazard outlives the
// file name: linkage is a property of the declaration, not of the file it sits in. Anything that
// must be non-template belongs in Actor.cpp.
//
// `inline` is NOT a workaround. It makes the link succeed and leaves N definitions of one
// entity in the program, which is the identity-duplication class this release spent a whole
// step fixing (see qb/utility/abi.h).
// ============================================================================================

namespace qb {

template <callback_type _Actor>
void
Actor::registerCallback(_Actor &actor) const {
    VirtualCore::_handler->registerCallback(actor);
}

template <callback_type _Actor>
void
Actor::unregisterCallback(_Actor &actor) const noexcept {
    VirtualCore::_handler->unregisterCallback(actor.id());
}

template <event_type _Event, actor_type _Actor>
void
Actor::registerEvent(_Actor &actor) const {
    VirtualCore::_handler->registerEvent<_Event>(actor);
}

template <event_type _Event, actor_type _Actor>
void
Actor::unregisterEvent(_Actor &actor) const noexcept {
    VirtualCore::_handler->unregisterEvent<_Event>(actor);
}

template <typename _Event>
void
Actor::unregisterEvent() const noexcept {
    VirtualCore::_handler->unregisterEvent<_Event>(*this);
}

template <typename _Actor, typename... _Args>
ActorHandle<_Actor>
Actor::addRefActor(_Args &&...args) const {
    return ActorHandle<_Actor>(VirtualCore::_handler->template addReferencedActor<_Actor>(std::forward<_Args>(args)...));
}

template <typename _Actor>
_Actor *
ActorHandle<_Actor>::get() const noexcept {
    if (!_id.is_valid())
        return nullptr;
    // Must be resolved from the owning VirtualCore's worker thread.
    auto *handler = VirtualCore::_handler;
    if (!handler)
        return nullptr;
    // findActor is phase-aware: nullptr while the actor is still Activating, and after it
    // failed init / died. So `get()` returns a usable pointer only for an *active* actor.
    auto *resolved = handler->template findActor<_Actor>(_id);
    // Resolution is read-only; the reserved cache field is not an authoritative lookup.
    return resolved;
}

template <typename _Event, typename... _Args>
_Event &
Actor::push(ActorId const &dest, _Args &&...args) const noexcept {
    return VirtualCore::_handler->template push<_Event>(dest, id(), std::forward<_Args>(args)...);
}

template <typename _Event, typename... _Args>
void
Actor::send(ActorId const &dest, _Args &&...args) const noexcept {
    VirtualCore::_handler->template send<_Event, _Args...>(dest, id(), std::forward<_Args>(args)...);
}

template <typename _Event, typename... _Args>
_Event
Actor::build_event(ActorId const source, _Args &&...args) const {
    _Event event{std::forward<_Args>(args)...};
    VirtualCore::fill_event(event, id(), source);
    return event;
}

template <typename _Required>
bool
Actor::require_type() const noexcept {
    broadcast<PingEvent>(type_id<_Required>());
    return true;
}

template <typename... _Types>
bool
Actor::require() const noexcept {
    return (require_type<_Types>() && ...);
}

template <typename _Event, typename... _Args>
void
Actor::broadcast(_Args &&...args) const noexcept {
    VirtualCore::_handler->template broadcast<_Event, _Args...>(id(), std::forward<_Args>(args)...);
}

template <typename Tag>
ActorId
Actor::getServiceId(CoreId const index) noexcept {
    // Through `registerIndex<Tag>()`, like every reader of a service id: `ServiceActor<Tag>::ServiceIndex` is 0 until
    // its dynamic initialiser has run, and that initialiser is unordered against every other static -- a read of it
    // from another global's initialiser saw 0: NotFound on core 0, a "valid" id designating nothing elsewhere (Huly
    // QB-1007). A tag refused at registration yields `{0, index}`, which `is_valid()` rejects. Past the first call
    // this is arithmetic: nothing here proves that a service of `Tag` runs on `index`.
    return {registerIndex<Tag>(), index};
}

template <typename _ServiceActor>
_ServiceActor *
Actor::getService() const noexcept {
    return VirtualCore::_handler->getService<_ServiceActor>();
}

template <event_type _Event, typename... _Args>
Actor::EventBuilder &
Actor::EventBuilder::push(_Args &&...args) noexcept {
    dest_pipe.push<_Event>(std::forward<_Args>(args)...);
    return *this;
}

template <typename Tag>
ServiceId
Actor::registerIndex() noexcept {
    // ServiceIndex's initialiser calls this at static initialisation, so every tag the program names registers before
    // any core exists; reading it here is a real reference, which a linker dropping unreferenced data cannot discard
    // with that initialiser. Once initialised it holds the id: one plain load, what its readers always paid. Until
    // then -- from another global's initialiser -- and for good after a refused registration it is 0: then a slot,
    // filled under the registry mutex, which refuses a first registration while a core is alive (Huly QB-1007).
    if (ServiceId sid = ServiceActor<Tag>::ServiceIndex; sid != 0) [[likely]] // no `const`: cl 19.44 warns of a pinned id's test (C4127)
        return sid;
    static std::atomic<ServiceId> slot{0};
    if (const ServiceId sid = slot.load(std::memory_order_acquire); sid != 0)
        return sid;
    return VirtualCore::__register_service__(slot, type_id<Tag>());
}

// CoroContext implementation (needs VirtualCore access)

template <typename _Event, typename... Args>
_Event &
CoroContext::push(Args &&...args) const {
    return VirtualCore::_handler->template push<_Event>(actor_id_, actor_id_, std::forward<Args>(args)...);
}

template <typename _Event, typename... Args>
_Event &
CoroContext::push_to(ActorId dest, Args &&...args) const {
    return VirtualCore::_handler->template push<_Event>(dest, actor_id_, std::forward<Args>(args)...);
}

template <typename _Event, typename... Args>
void
CoroContext::broadcast(Args &&...args) const {
    VirtualCore::_handler->template broadcast<_Event>(actor_id_, std::forward<Args>(args)...);
}

template <typename E>
bool
Actor::resolve_ask(E &e) const noexcept {
    return qb::detail::ask_deliver(e.correlation_id, id(), e);
}

// Coroutine support implementation

namespace detail {

/**
 * @brief RAII guard: one more in the actor's active-coroutine census while a wrapper frame lives, from the call that
 *        spawns it until it completes or is destroyed (even after the owning actor is
 *        gone — the handle keeps the cell alive). Shared by both spawn wrappers so
 *        the count lives in one place. One thread, by construction (`detail::coro_census`), hence no atomic.
 */
struct coro_count_guard {
    coro_census_ref c;
    explicit coro_count_guard(coro_census_ref census) noexcept
        : c(std::move(census)) {
        ++c->active;
    }
    coro_count_guard(coro_count_guard const &)            = delete;
    coro_count_guard &operator=(coro_count_guard const &) = delete;
    ~coro_count_guard() {
        --c->active;
    }
};

/**
 * @brief Report an exception that escaped the body of an `Actor::spawn` / `spawn_detached` coroutine.
 * @param owner The spawning actor's id, captured by value in the wrapper frame — the actor itself may already be gone.
 * @param api   `"spawn"` or `"spawn_detached"`, so the diagnostic names the call the user wrote.
 * @param ep    The escaped exception. Never null when called from a `catch (...)`.
 * @details A spawned coroutine has NO continuation and no `task<>` owner, so `unhandled_exception()` parks the
 *          `exception_ptr` in a promise that is then destroyed by the scheduler's frame drain and read by nobody:
 *          MEASURED before this landed, a `throw std::runtime_error(...)` after a `co_await` in a `spawn` body
 *          produced no output at any log level, left `Main::hasError()` false, and the engine ran on. That is the
 *          only silent failure path left in the actor surface — `onInit()` throwing is already reported at
 *          `VirtualCore.cpp:791-801`, and this brings the two into line. It does not change control flow: the frame
 *          still unwinds, RAII still runs and the counter guard above still fires, exactly as before.
 *          Defined out of line in `Actor.cpp` so this header pulls in no I/O machinery, and so the reporting policy
 *          lives in one place. `qb::io::async::cancelled_error` never reaches here — both wrappers below take it
 *          first, because a scope being cancelled is the teardown protocol rather than a failure.
 */
void report_unhandled_coroutine_exception(ActorId owner, char const *api, std::exception_ptr ep) noexcept;

/**
 * Wrapper coroutine that owns the user's callable and the CoroContext
 * by value inside the coroutine frame. This prevents the "dangling lambda"
 * problem: when spawn_detached() receives a temporary lambda, the closure is
 * destroyed after the call — but the coroutine frame (which holds `func`
 * and `ctx` as value parameters) keeps them alive across all suspension
 * points.
 *
 * The shared_ptr<atomic> counter is decremented via RAII when the wrapper
 * completes or is destroyed (even if the owning actor has been deleted).
 *
 * Decision log:
 *   Two coroutine frames per spawn_detached are inherent to the design
 *   (wrapper frame + user body frame). We **intentionally** keep the
 *   wrapper because:
 *     1. Frame allocation cost is already amortised by the thread-local
 *        pooled allocator — a steady-state spawn/despawn
 *        cycle burns zero `malloc`/`free`.
 *     2. Removing the wrapper would require either embedding a completion
 *        hook in every `task<void>::promise_type` (taxes all coroutines
 *        in the codebase, even non-actor ones) or a scheduler-side
 *        completion map (extra hash lookup per frame teardown).
 *     3. The wrapper is the single point that enforces actor lifetime
 *        safety (counter RAII + value-capture of func/ctx).
 */
template <typename Func>
qb::io::async::task<void>
actor_coro_wrapper(Func func, CoroContext ctx, coro_census_ref counter) {
    coro_count_guard              guard{std::move(counter)};
    qb::io::async::detail::called made{func, ctx}; // in the call that spawns: refused its memory, it leaves from here
    try {
        co_await made;
        if constexpr (!decltype(made)::is_task)
            co_await made.answer();
    } catch (const qb::io::async::cancelled_error &) {
        // A detached coroutine joined no scope, so this can only come from a token the user
        // manages themselves — their control flow, not a failure. Silent, as it already was.
    } catch (...) {
        report_unhandled_coroutine_exception(ctx.id(), "spawn_detached", std::current_exception());
    }
}

/**
 * Wrapper for `spawn`. Same ownership / counter-RAII semantics as
 * `actor_coro_wrapper`, but it **swallows `qb::io::async::cancelled_error`** — the
 * expected signal when the actor's coroutine scope is cancelled on kill/destroy, so a
 * scoped coroutine being torn down is not surfaced as an error. Templated on the
 * context type so it accepts a `ScopedCoroContext` by value (kept alive in the frame).
 */
template <typename Func, typename Ctx>
qb::io::async::task<void>
actor_scoped_coro_wrapper(Func func, Ctx ctx, coro_census_ref counter) {
    coro_count_guard              guard{std::move(counter)};
    qb::io::async::detail::called made{func, ctx}; // as in `actor_coro_wrapper`
    try {
        co_await made;
        if constexpr (!decltype(made)::is_task)
            co_await made.answer();
    } catch (const qb::io::async::cancelled_error &) {
        // Expected on actor-scope cancellation (kill/destroy) — swallow.
    } catch (...) {
        // Anything else is a real failure with nowhere to propagate: no continuation, no
        // `task<>` owner. Report it rather than dropping it — see the note on the function.
        report_unhandled_coroutine_exception(ctx.id(), "spawn", std::current_exception());
    }
}

} // namespace detail

template <typename Func>
void
Actor::spawn_detached(Func &&func) const {
    spawn_detached(std::string_view{}, std::forward<Func>(func));
}

template <typename Func>
void
Actor::spawn(Func &&func) const {
    spawn(std::string_view{}, std::forward<Func>(func));
}

template <typename Func>
void
Actor::spawn_detached(std::string_view name, Func &&func) const {
    __resolve_coro_scheduler__();
    __ensure_coro_counter__(); // lazily allocate the shared census on first use.

    CoroContext ctx(this);

    // actor_coro_wrapper takes func BY VALUE → stored in the coroutine frame.
    // The scheduler takes ownership of the wrapper task's handle; an empty name stores nothing.
    qb::io::async::detail::spawn_called(*coro_scheduler_, name, detail::actor_coro_wrapper(std::forward<Func>(func), ctx, active_coroutines_));
}

template <typename Func>
void
Actor::spawn(std::string_view name, Func &&func) const {
    __resolve_coro_scheduler__();
    __ensure_coro_scope__(); // lazily allocate the real cancellation token on first use.
    __ensure_coro_counter__();

    // ScopedCoroContext carries the actor id + a copy of the scope token; the wrapper
    // stores it by value in the coroutine frame, so the token's shared state safely
    // outlives the actor.
    ScopedCoroContext ctx(this, _coro_scope);

    qb::io::async::detail::spawn_called(*coro_scheduler_, name,
                                        detail::actor_scoped_coro_wrapper(std::forward<Func>(func), std::move(ctx), active_coroutines_));
}

namespace detail {
/**
 * @brief Removes the entry of @p id from a core's list of ticking actors (`VirtualCore::_callback_list`, Huly QB-1284).
 * @details @p at holds each entry's position in @p list, by its actor's id (`registerCallback()` records it as it
 *          appends). The entry is found there, the last entry moves into its place and the position recorded for that
 *          entry follows it: two lookups and one move, whatever the number of ticking actors -- where the search it
 *          replaced read every entry ahead of the one it removed. The others tick in the order the search left too: the
 *          last entry in the removed one's place, every other where it was. False when @p id has no entry. A template so
 *          that a test runs this step on entries and ids that count what it reads; the core calls it with its own.
 */
template <typename List, typename Index, typename Found>
QB_NOINLINE void
erase_ticking_at(List &list, Index &at, Found const found) noexcept {
    const auto hole = found->second;
    at.erase(found);
    if (hole + 1 != list.size()) {
        list[hole] = list.back();
        if (const auto moved = at.find(list[hole].id); moved != at.end())
            moved->second = hole;
    }
    list.pop_back();
}

/// The lookup alone stands in the caller: most actors that end never ticked, and pay for nothing more.
template <typename List, typename Index, typename Id>
inline bool
erase_ticking(List &list, Index &at, Id const &id) noexcept {
    const auto found = at.find(id);
    if (found == at.end())
        return false;
    erase_ticking_at(list, at, found);
    return true;
}
} // namespace detail

} // namespace qb
#endif // QB_CORE_H
