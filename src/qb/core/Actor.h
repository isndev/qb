/**
 * @file qb/core/Actor.h
 * @brief Actor base class and core actor model implementation
 *
 * This file defines the core Actor class which serves as the base class for all actors
 * in the QB Actor Framework. It implements the fundamental actor model concepts
 * including message passing via events, lifecycle management, and actor identification.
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

#ifndef QB_ACTOR_H
#define QB_ACTOR_H
#include <algorithm>
#include <any>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <stdexcept>
#include <map>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>
// include from qb
#include <qb/system/container/unordered_map.h>
#include <qb/utility/abi.h>                   /* QB_ABI_ANCHOR */
#include <qb/system/allocator/thread_arena.h> /* Actor::operator new / delete */
#include <qb/utility/nocopy.h>
#include <qb/utility/type_traits.h>
#include <qb/io/async/coroutine.h>
#include "CoreStats.h"
#include "DeathWatch.h"
#include "Event.h"
#include "ICallback.h"
#include "Pipe.h"

#ifdef __GNUG__
#include <cstdlib>
#include <cxxabi.h>
#include <memory>
#endif

namespace qb {

class VirtualCore;
class ActorProxy;
class Service;
class Event;
class ICallback;
class Actor;             // Forward declaration for concepts
class ScopedCoroContext; // Forward for Actor::context() (defined after the Actor body)
template <typename _Actor>
class ActorHandle; // Forward for Actor::addRefActor (RefActorHandle is an alias of this)

/**
 * @brief Tag type used to opt out of registering the five default event handlers
 *        (KillEvent, SignalEvent, UnregisterCallbackEvent, PingEvent, RequireEvent) on construction.
 * @ingroup Actor
 * @details
 * Pass `qb::no_default_events` to the protected `Actor` constructor for a lightweight actor that registers no system
 * events — meant for pools of short-lived actors that want none of the five. Since the default events dispatch
 * through the actor registry (`qb::default_events_t`), registering them costs five pointer stores, so this is an
 * opt-out from the SUBSCRIPTIONS (an actor nobody can ping, kill or signal), no longer a measurable saving.
 * @warning **Register `qb::SignalEvent`, not `qb::KillEvent`.** `Main::stop()`, SIGINT and SIGTERM reach an actor ONLY
 * as a `SignalEvent` (synthesised per core, `VirtualCore.cpp:1793-1795`); nothing in the engine ever sends a `KillEvent`.
 * MEASURED: registering only `KillEvent` — what this note used to advise — leaves `Main::join()` hanging forever.
 */
struct no_default_events_t {
    explicit constexpr no_default_events_t() noexcept = default;
};

/** @brief Inline constexpr tag value; see `qb::no_default_events_t`. @ingroup Actor */
QB_ABI_ANCHOR inline constexpr no_default_events_t no_default_events{};

/**
 * @brief The five system events every `qb::Actor` subscribes to on construction, in the order the
 *        actor stores their handlers.
 * @ingroup Actor
 * @details
 * These five are not routed through the per-core event table at all. Each actor carries one
 * dispatch pointer per default event (`Actor::_default_on`) and the core resolves them through its
 * actor registry — the same `sid`-indexed slot every other lookup already uses — so registering
 * them costs five pointer stores per actor instead of five dense-table inserts (32 bytes and a
 * bounds/resize check apiece), and unregistering them at removal costs nothing at all: the
 * pointers die with the actor. Everything else an actor registers still goes through the table.
 * Measured on savina/fib (57 312 actor lifetimes per repetition) the five default subscriptions
 * and their removal were ~40 % of the 200 ns an actor lifetime cost after the dense table landed.
 *
 * The order is load-bearing only for `default_event_index`; nothing else depends on it.
 */
using default_events_t = std::tuple<KillEvent, SignalEvent, UnregisterCallbackEvent, PingEvent, RequireEvent>;

namespace detail {
template <typename E, typename Tuple, std::size_t... I>
constexpr int
default_event_index_of(std::index_sequence<I...>) noexcept {
    int index = -1;
    ((std::is_same_v<E, std::tuple_element_t<I, Tuple>> ? (index = static_cast<int>(I), 0) : 0), ...);
    return index;
}

/**
 * @brief Census of an actor's live coroutine frames, shared between the actor and every
 *        wrapper frame it spawned; same-thread, intrusively reference-counted, NOT atomic.
 * @details The actor, its wrapper frames and the `VirtualCore` that destroys it all live
 *          on one thread: frames are owned by the thread-local `CoroutineScheduler`, the
 *          actor is deleted by its own core's `removeActor`, and a frame that outlives the
 *          actor still dies on that thread. So neither the count of live frames nor the
 *          count of handles to this cell is ever touched concurrently, and it used to be
 *          a `std::shared_ptr<std::atomic<std::size_t>>` anyway — two atomic RMWs per
 *          spawn for the census, two more per handle copy. Each of those is a full fence
 *          on x86; measured on savina/bank-transaction (one `qb::ask` per transfer, one
 *          core) as part of the 29 % of core time that atomic refcounting on the coroutine
 *          path cost. See `qb::io::async::cancellation_token::state::refs` for the twin.
 */
struct coro_census {
    std::size_t   active{0}; ///< live wrapper frames (spawned, not yet destroyed).
    std::uint32_t refs{1};   ///< handles to this cell: the actor's, plus one per live frame.
};

/**
 * @brief Owning handle to a `coro_census`: copy = increment, destroy = decrement/delete.
 *        Empty by default (an actor that never spawns allocates nothing).
 */
class coro_census_ref {
    coro_census *_c{nullptr};

    static void
    release(coro_census *c) noexcept {
        if (c && --c->refs == 0)
            delete c;
    }

public:
    coro_census_ref() noexcept = default;
    /** @brief Allocate a fresh cell owned by this handle alone. */
    static coro_census_ref
    make() {
        coro_census_ref r;
        r._c = new coro_census;
        return r;
    }
    coro_census_ref(const coro_census_ref &other) noexcept
        : _c(other._c) {
        if (_c)
            ++_c->refs;
    }
    coro_census_ref(coro_census_ref &&other) noexcept
        : _c(std::exchange(other._c, nullptr)) {}
    coro_census_ref &
    operator=(const coro_census_ref &other) noexcept {
        if (other._c)
            ++other._c->refs; // before the release, so self-assignment cannot free the cell
        release(_c);
        _c = other._c;
        return *this;
    }
    coro_census_ref &
    operator=(coro_census_ref &&other) noexcept {
        if (this != &other) {
            release(_c);
            _c = std::exchange(other._c, nullptr);
        }
        return *this;
    }
    ~coro_census_ref() {
        release(_c);
    }

    [[nodiscard]] explicit
    operator bool() const noexcept {
        return _c != nullptr;
    }
    [[nodiscard]] coro_census *
    operator->() const noexcept {
        return _c;
    }
};
} // namespace detail

/**
 * @brief Position of `E` in `qb::default_events_t`, or -1 when `E` is not a default event.
 * @ingroup Actor
 * @details cv-ref qualifiers on `E` are ignored. A type DERIVED from a default event (e.g. a
 *          `struct MyKill : qb::KillEvent`) is not one — it has its own type id and is routed
 *          through the event table like any user event.
 */
template <typename E>
inline constexpr int default_event_index =
    detail::default_event_index_of<std::remove_cvref_t<E>, default_events_t>(std::make_index_sequence<std::tuple_size_v<default_events_t>>{});

/** @brief Satisfied by exactly the five types in `qb::default_events_t`. @ingroup Actor */
template <typename E>
concept is_default_event = (default_event_index<E> >= 0);

/**
 * @brief Concept for event types that derive from qb::Event
 * @ingroup Concepts
 * @tparam T Type to check
 */
template <typename T>
concept event_type = std::is_base_of_v<Event, T>;

/**
 * @brief Concept for actor types that derive from qb::Actor
 * @ingroup Concepts
 * @tparam T Type to check
 */
template <typename T>
concept actor_type = std::is_base_of_v<Actor, T>;

/**
 * @brief Concept for service types that derive from qb::Service
 * @ingroup Concepts
 * @tparam T Type to check
 */
template <typename T>
concept service_type = std::is_base_of_v<Service, T>;

/**
 * @brief Concept for types that implement ICallback interface
 * @ingroup Concepts
 * @tparam T Type to check
 */
template <typename T>
concept callback_type = std::is_base_of_v<ICallback, T>;

/**
 * @brief Concept for event types that are trivially destructible (for unordered send)
 * @ingroup Concepts
 * @tparam T Type to check
 */
template <typename T>
concept trivial_event = event_type<T> && std::is_trivially_destructible_v<T>;

/**
 * @brief Concept for QOS0 event types (fire-and-forget, unordered delivery)
 * @ingroup Concepts
 * @tparam T Type to check
 */
template <typename T>
concept event_qos0_type = std::is_base_of_v<EventQOS0, T>;

// `service_event_type` was declared HERE through 2.6.0; in 3.0 it moved to Event.h (see the
// banner at the tail of that header). Pipe.h, which this header includes above -- long
// before this point -- needs the concept for its own template bodies and cannot reach a
// declaration made down here. It still arrives through the `#include "Event.h"` above,
// unchanged, so no consumer has to write anything differently. `event_qos0_type` above stays
// put: only VirtualCore's bodies use it, and they see a complete Actor.h. This block holds the
// LINE COUNT -- 87 `Actor.h:NNN` citations anchor below it and a plain deletion moves them all.

/**
 * @class Actor
 * @brief Base class for all actors in the qb framework
 * @ingroup Actor
 *
 * The Actor class is the fundamental unit of computation in the qb framework.
 * Actors communicate exclusively by passing messages (events) to each other,
 * which are processed by event handlers. This messaging pattern ensures
 * isolation and prevents shared mutable state, making the system more robust
 * for concurrent and distributed applications.
 *
 * Each actor:
 * - Has a unique identity (ActorId)
 * - Processes events asynchronously
 * - Can send events to other actors
 * - Manages its own internal state
 * - Has a well-defined lifecycle
 *
 * Example usage:
 * @code
 * class MyActor : public qb::Actor {
 * private:
 *     int counter = 0;
 *
 * public:
 *     // Custom event type
 *     struct IncrementEvent : qb::Event {
 *         int amount;
 *         IncrementEvent(int amt) : amount(amt) {}
 *     };
 *
 *     qb::io::async::task<bool> onInit() override {
 *         // Register event handlers (an async onInit may also co_await — see onInit() docs)
 *         registerEvent<IncrementEvent>(*this);
 *         registerEvent<qb::KillEvent>(*this);
 *         QB_LOG_INFO("MyActor initialized with ID: " << id());
 *         co_return true;
 *     }
 *
 *     void on(const IncrementEvent& event) {
 *         counter += event.amount;
 *         QB_LOG_INFO("Counter updated to: " << counter);
 *     }
 *
 *     void on(const qb::KillEvent& event) {
 *         QB_LOG_INFO("MyActor shutting down...");
 *         kill();
 *     }
 * };
 *
 * // Added to the engine (`qb::Main main;`) before it starts, then sent an event from a handler of another actor:
 * auto actor_id = main.addActor<MyActor>(0);
 * to(actor_id).push<MyActor::IncrementEvent>(5);
 * @endcode
 */
class Actor : nocopy {
    friend class VirtualCore;
    friend class ActorProxy;
    friend class Service;
    friend struct std::default_delete<Actor>;

    const char *name = "unnamed";
    ActorId     _id;
    /**
     * @brief Liveness flag — drives actor destruction in the workflow loop.
     *
     * @note Thread-ownership model
     *       - This flag is **single-writer / single-reader**: both sides
     *         always run on the exact same `VirtualCore` worker thread (the
     *         one that hosts this actor). `VirtualCore` is strictly
     *         thread-affine — an actor never migrates between cores, and
     *         remote senders only enqueue `KillEvent`s into the core's
     *         mailbox; they never flip this flag directly.
     *       - Therefore no atomicity, no memory fence and no lock is
     *         required: the owning core reads/writes `_alive` under the
     *         sequential semantics of a single thread, exactly like any
     *         other member of `Actor`.
     *       - `mutable` lets `kill() const` flip it while preserving a
     *         *const-correct* public API (handlers commonly receive events
     *         by value/ref under a const `this`).
     *       - External observers **must not** read this flag. They should
     *         use `qb::RefActorHandle<T>` which resolves
     *         liveness through `VirtualCore::findActor<T>()` on the
     *         owning core.
     */
    mutable bool _alive = true;
    /**
     * @brief Activation flag — `false` only while a *suspended* `onInit()` is in flight.
     *
     * @details An actor is *active* once its `onInit()` coroutine has completed
     *          successfully. The common case (no `co_await` in `onInit`) completes
     *          synchronously, so `_activated` is never observed `false`. It is flipped
     *          `false` by the owning core only when an `onInit()` actually suspends, and
     *          back `true` when it resumes to completion. Same single-writer /
     *          single-reader thread-affinity contract as `_alive`. `is_active()` ==
     *          `_alive && _activated` is the phase oracle, and it has exactly TWO
     *          consumers: `VirtualCore::findActor<T>()` (hence every `ActorHandle`
     *          accessor) and `VirtualCore::isActorAlive()` (hence `is_actor_alive()`).
     *          `getService<T>()` is deliberately NOT one of them, and the inbound-event
     *          dispatch gate keys off `VirtualCore::_activating` membership rather than
     *          this flag. The full inventory — who is withheld during the Activating
     *          window, who is not, and why — is the table on `is_active()` below.
     */
    mutable bool  _activated    = true;
    bool          _init_started = false; // owning core: prevents a second drive of constructor-created children
    std::uint32_t id_type       = 0u;

    /**
     * @brief Dispatch pointer for the corresponding default event, or nullptr while unregistered.
     * @details Signature of `VirtualCore::default_trampoline<_Actor, _Event>`, which recasts to the
     *          registering `_Actor` type and calls its `on(_Event &)` — so a derived class that
     *          re-registers a default event with its own type (`registerEvent<qb::KillEvent>(*this)`
     *          from `onInit()`) replaces the base handler exactly as it did through the table.
     *          Indexed by `qb::default_event_index<E>`. Initialized by the base constructor through
     *          `VirtualCore::__initialize_default_events__`, then written by `registerEvent` /
     *          `unregisterEvent`. Read only by the core's `DefaultEventResolver<E>` on the owning
     *          thread; all five are nullptr for an actor built with `qb::no_default_events`.
     */
    using DefaultDispatch = void (*)(Actor &, Event &);
    std::array<DefaultDispatch, std::tuple_size_v<default_events_t>> _default_on{};

    /**
     * @brief Check if this actor is of a specific type
     *
     * @tparam _Type The type to check against
     * @return true if the actor is of the specified type
     * @return false otherwise
     * @private
     */
    template <typename _Type>
    bool require_type() const noexcept;

    /**
     * @brief Constructor with specified actor ID
     *
     * @param id The actor ID to assign
     * @private
     */
    explicit Actor(ActorId id) noexcept;

protected:
    /**
     * @brief The service id of `Tag`, registering `Tag` on first use: the ONE reader of a service id (Huly QB-1007)
     *
     * @tparam Tag Type tag for the service; must be a **complete** type (reaches `typeid(Tag)`)
     * @return ServiceId The service ID; 0 -- the sid of NotFound -- when a first registration is refused (a core is alive)
     * @private
     */
    template <typename Tag>
    static ServiceId registerIndex() noexcept;

    /**
     * @name Construction/Destruction
     * @{
     */

    /**
     * @brief Default constructor
     *
     * Takes the id reserved for this construction, or reserves one; an actor there is no slot or no memory for
     * has an invalid id, and its admission fails.
     */
    Actor() noexcept;

    /**
     * @brief Lightweight constructor that skips the default event registrations.
     * @param tag `qb::no_default_events` — selects this overload.
     * @details
     * Unlike the default constructor, this overload does **not** register handlers for
     * `KillEvent`, `SignalEvent`, `UnregisterCallbackEvent`, `PingEvent`, or `RequireEvent`.
     * The derived class registers, in `onInit()`, every system event it expects. For shutdown that means
     * **`qb::SignalEvent`** — `Main::stop()` and the terminal signals arrive only as one — plus `qb::KillEvent` if a
     * peer will kill this actor by pushing one. See the @warning on `qb::no_default_events_t`.
     *
     * Intended for pools of short-lived actors that want none of the five; see `qb::default_events_t`
     * for why the subscriptions themselves are no longer the cost they were.
     */
    explicit Actor(no_default_events_t tag) noexcept;

    /**
     * @brief Virtual destructor
     *
     * Ensures proper cleanup of derived actor classes.
     * @note Called after the actor logic has completed and it has been removed from the engine.
     */
    virtual ~Actor() noexcept = default;

    /**
     * @brief Asynchronous initialization callback, called once after construction and ID assignment.
     *
     * Invoked when the actor is added to the system, before it processes any business
     * events. Override it to register event handlers and set up actor state. Because it
     * is a coroutine (`qb::io::async::task<bool>`) it **may `co_await`** — sleep, await
     * I/O, or query a peer — and the owning core keeps serving its other actors while this
     * one's init is in flight.
     *
     * While `onInit()` is suspended the actor is *Activating*: inbound **unicast business
     * events are stashed** and replayed (FIFO) once it becomes active; broadcasts (incl.
     * `KillEvent`) still pass through, and a `co_await` that never completes is bounded by
     * the activation deadline. Use `context()` to obtain a cancellation-aware context
     * (`co_await context().sleep(...)`), so a kill during init unwinds the coroutine cleanly.
     *
     * @return `co_return true`  → initialization succeeded; the actor becomes active.
     * @return `co_return false` → initialization failed; the actor is killed and removed
     *         from the engine. An uncaught exception is also treated as failure.
     * @details Crucial for `registerEvent<EventType>(*this)` calls. An init that needs no
     *          `co_await` simply `co_return`s — it completes synchronously on the first
     *          resume and never pays the suspended-activation machinery.
     * Example:
     * @code
     * qb::io::async::task<bool> onInit() override {
     *   registerEvent<CustomEvent>(*this);
     *   registerEvent<qb::KillEvent>(*this);     // graceful shutdown
     *
     *   _my_resource = std::make_unique<MyResource>();
     *   if (!_my_resource) {
     *     QB_LOG_CRIT(*this << " failed to allocate MyResource");
     *     co_return false;                       // initialization failed
     *   }
     *
     *   co_await context().sleep(std::chrono::milliseconds{1}); // optional async work
     *   co_return true;                          // initialization successful
     * }
     * @endcode
     */
    virtual qb::io::async::task<bool>
    onInit() {
        co_return true;
    }

public:
    /**
     * @brief Terminate this actor and mark it for removal from the system.
     *
     * Marks the actor for removal from the system. After calling this method,
     * the current handler can finish. The core disposes of queued events for this actor without
     * invoking its handlers. The core destroys the actor later.
     *
     * This method is typically called from within an event handler (e.g., `on(qb::KillEvent&)`)
     * when the actor decides to terminate itself, or it can be triggered by sending a `KillEvent`
     * to the actor.
     * @note This method only flags the actor for termination; the actual destruction
     *       and `~Actor()` call occur later, managed by the `VirtualCore`. It asks for no memory: the actor's place
     *       among the dead was taken when it was admitted.
     */
    void kill() const noexcept;

    /**
     * @brief Watch another actor: receive one `qb::DownEvent` when it is gone (Huly QB-51).
     * @param target The actor to watch, on any core.
     * @details Every watch is answered once, with a `qb::DownReason`: after the target's destructor
     *          ran, whatever ended it -- a `kill()`, an `onInit()` that failed or threw, the
     *          engine's shutdown; at once for an id that holds no actor (`unknown`); and with
     *          `core_stopped` when the target's core stopped before the watch reached it, even at
     *          the very moment it stops, ended on an exception that escaped a handler there, or
     *          stopped before it had the memory to send the notice.
     *          Register the event (`registerEvent<qb::DownEvent>(*this)`) to receive it. Watching
     *          an actor already watched is a no-op until the answer arrives; watching oneself is
     *          ignored. The watch ends with the watcher: a watcher that dies first is never
     *          notified, and its watches are withdrawn. Costs nothing to an actor nobody watches,
     *          nor to any pass.
     * @throws std::bad_alloc when this core has no memory to open the watch or to send its request: nothing is watched
     *         then (Huly QB-1306).
     * @note A notice, or a withdrawal, that a core has no memory to send is kept and sent again a millisecond later. The
     *       target's core, when it has no memory to register the watch, ends as on an exception that escaped a handler.
     * @note Reused slots have different instance IDs. A logical service watch resolves once
     *       on the target core; its answer retains the logical address that was requested.
     */
    void watch(ActorId target) const;

    /**
     * @brief Stop watching `target` (`watch()`); a no-op if it was not watched, or already answered.
     * @details No `qb::DownEvent` of that watch arrives after the call, not even one already on
     *          its way.
     */
    void unwatch(ActorId target) const noexcept;

    /**
     * @}
     */

    /**
     * @name Allocation
     * @brief The actor object lives in its core thread's `qb::allocator::thread_arena`.
     * @details An actor is created and destroyed on ONE thread -- its `VirtualCore`'s -- by
     *          construction (the constructors assert it, `VirtualCore::removeActor()` runs
     *          there), so the object's storage comes from a thread-private size-class arena:
     *          a free-list pop and push per lifetime instead of a `malloc` / `free` pair, blocks
     *          bump-allocated from 2 MB `slab_cache` slabs that stay mapped and warm across
     *          engines. Measured on qb-vs-others `savina/fib` (57 312 lifetimes in one window):
     *          that pair was 27.8 % of the core on WSL2 g++-14 (Huly QB-212). These are the
     *          usual, aligned and placement forms; a derived class that declares its own
     *          `operator new` / `operator delete` hides them, which is how a custom pool plugs
     *          in beside `qb::allocate_actor<T>` (the CONSTRUCTION customization point). The
     *          sized `operator delete` is the one `std::unique_ptr<Actor>`'s `delete` reaches
     *          through the virtual destructor, with the dynamic type's size.
     * @{
     */
    static void *
    operator new(std::size_t const size) {
        return qb::allocator::thread_arena::allocate(size);
    }
    static void *
    operator new(std::size_t const size, std::align_val_t const align) {
        return qb::allocator::thread_arena::allocate(size, static_cast<std::size_t>(align));
    }
    static void *
    operator new(std::size_t, void *const where) noexcept {
        return where; // placement: `new (mem) MyActor(...)` keeps compiling
    }
    static void
    operator delete(void *const p, std::size_t const size) noexcept {
        qb::allocator::thread_arena::deallocate(p, size);
    }
    static void
    operator delete(void *const p, std::size_t const size, std::align_val_t const align) noexcept {
        qb::allocator::thread_arena::deallocate(p, size, static_cast<std::size_t>(align));
    }
    static void
    operator delete(void *, void *) noexcept {} // the placement form's matching delete
    /**
     * @}
     */

public:
    /**
     * @name Built-in Event Handlers
     * @{
     */

    /**
     * @brief Handler for KillEvent.
     *
     * Default handler for the KillEvent which terminates the actor by calling `this->kill()`.
     * Derived classes can override this handler to perform cleanup actions
     * before termination, but should typically call `Actor::kill()` or `this->kill()`
     * at the end of their implementation to ensure proper termination.
     *
     * @param event The received kill event (often unused in overrides, but available).
     * @note **Do not write `override`.** This handler is not virtual — event dispatch here is
     *       static, resolved by the router against the most-derived overload set, so a derived
     *       `on(qb::KillEvent const &)` *hides* this one rather than overriding it. Spelling
     *       `override` is `error: only virtual member functions can be marked 'override'`.
     *       The same applies to every other built-in handler below.
     * Example of overriding:
     * @code
     * void on(qb::KillEvent const &event) {
     *   QB_LOG_INFO("Actor " << id() << " cleaning up before termination...");
     *   // Perform cleanup: close connections, release resources not handled by RAII, etc.
     *   closeConnections();
     *   releaseResources();
     *
     *   // Finally, ensure the actor is marked for termination
     *   Actor::kill(); // Or just kill();
     * }
     * @endcode
     */
    void on(KillEvent const &event) noexcept;

    /**
     * @brief Handler for SignalEvent.
     *
     * `SIGINT` and `SIGTERM` are terminal: for either one the default handler calls `kill()`,
     * so a Ctrl-C or a container stop unwinds every actor. `Main::start()` installs both.
     *
     * Every other signal is delivered but is **not** terminal — the default handler ignores
     * it. A signal you add with `qb::Main::registerSignal()` (`SIGHUP`, `SIGUSR1`, ...) arrives
     * here for a config reload or a stats dump; override this handler to act on it, and call
     * `kill()` there if that signal should stop the actor too.
     *
     * @param event The received signal event, containing `event.signum`.
     * Example of overriding:
     * @code
     * void on(qb::SignalEvent const &event) {
     *   if (event.signum == SIGUSR1) {
     *     QB_LOG_INFO("Actor " << id() << " received SIGUSR1, reloading configuration.");
     *     reloadConfig(); // stays alive: SIGUSR1 is not terminal
     *   } else {
     *     QB_LOG_INFO("Actor " << id() << " shutting down on signal " << event.signum);
     *     flushPendingWork();
     *     Actor::on(event); // kills the actor on SIGINT / SIGTERM, no-op otherwise
     *   }
     * }
     * @endcode
     */
    void on(SignalEvent const &event) noexcept;

    /**
     * @brief Handler for UnregisterCallbackEvent.
     *
     * This handler unregisters a previously registered callback for this actor.
     * It should generally not be overridden by derived classes as its behavior is fixed.
     *
     * @param event The received unregister callback event.
     * @note This event is usually sent internally when `unregisterCallback()` is called.
     */
    void on(UnregisterCallbackEvent const &event) noexcept;

    /**
     * @brief Handler for PingEvent.
     *
     * Responds to ping requests, primarily used for actor alive checks, diagnostics,
     * and by the `require<T>()` mechanism for actor discovery. The default implementation
     * sends a `RequireEvent` back to the source of the `PingEvent` if the ping type matches.
     *
     * @param event The received ping event, containing `event.type` to match against.
     * @note Derived classes typically do not need to override this unless they have
     *       very specific custom ping/discovery logic.
     */
    void on(PingEvent const &event) noexcept;

    /**
     * @brief Default handler for `RequireEvent` (auto-registered, like `KillEvent`/`PingEvent`).
     * @details Routes a discovery/liveness reply to its pending `co_await qb::ping` / `qb::require`
     *          via `resolve_require` — so those work with **no boilerplate**. Override only for the
     *          legacy fire-and-forget `require<...>()` + `is<T>()` dance; if you do and also use the
     *          coroutine form, call `resolve_require(e)` first (mirrors `resolve_ask`).
     */
    void on(RequireEvent &event) noexcept;

    /**
     * @brief Route a `RequireEvent` reply to its pending coroutine discovery.
     * @param e The received reply.
     * @return `true` for a live or obsolete own response consumed by this actor; `false`
     *         for legacy `correlation_id == 0` or an unrelated exchange.
     */
    [[nodiscard]] bool resolve_require(RequireEvent &e) const noexcept;

    /**
     * @}
     */

public:
    /**
     * @class EventBuilder
     * @brief Helper class for building and sending events to actors
     * @ingroup EventCore
     *
     * This class simplifies the process of sending multiple events to a target
     * actor. It provides a fluent interface for chaining event sends, ensuring
     * that events are delivered in the order they are pushed.
     */
    class EventBuilder {
        friend class Actor;
        Pipe dest_pipe;

        /**
         * @brief Build the owning destination pipe in place, without an intermediate copy
         * @param actor The sending actor
         * @param dest The destination actor
         */
        explicit EventBuilder(Actor const &actor, ActorId dest) noexcept
            : dest_pipe(actor.getPipe(dest)) {}

    public:
        EventBuilder()                                 = delete;
        EventBuilder(EventBuilder const &rhs) noexcept = default;

        /**
         * @brief Send a new event to the target actor
         *
         * Creates and sends an event of the specified type to the target actor.
         * The event is constructed with the provided arguments and will be
         * delivered in the order it was pushed.
         *
         * Example:
         * @code
         * // Send multiple events to an actor
         * to(targetActorId)
         *   .push<ReadyEvent>()
         *   .push<DataEvent>(buffer, size)
         *   .push<CompleteEvent>(status);
         * @endcode
         *
         * @tparam _Event The type of event to create and send
         * @tparam _Args Types forwarded to the event constructor.
         * @param args Arguments to forward to the event constructor
         * @return Reference to this EventBuilder for method chaining
         */
        template <event_type _Event, typename... _Args>
        EventBuilder &push(_Args &&...args) noexcept;
    };

    /**
     * @name Public Accessors
     * @{
     */

    /**
     * Get ActorId
     * @return ActorId of this actor. This ID is unique within the QB system.
     */
    [[nodiscard]] ActorId
    id() const noexcept {
        return _id;
    }

    /**
     * Get core index
     * @return CoreId (unsigned short) indicating the VirtualCore where this actor is running.
     */
    [[nodiscard]] CoreId getIndex() const noexcept;

    /**
     * Get derived class name.
     * @return A `std::string_view` of this actor's demangled class name.
     * @note The name is determined at compile time via `typeid`.
     */
    [[nodiscard]] std::string_view getName() const noexcept;

    /**
     * @brief Get the set of cores that this actor's VirtualCore can communicate with.
     * @return Const reference to a `CoreIdSet` representing connected cores.
     * @details This reflects the `CoreSet` the `VirtualCore` was initialized with.
     */
    [[nodiscard]] const CoreIdSet &getCoreSet() const noexcept;

    /**
     * @brief What this actor's `VirtualCore` has done since it started -- a copy of its counters.
     * @return A `qb::CoreStats` snapshot: loop passes, events received and sent (with their size in
     *         buckets), publish attempts that met a full mailbox, `qb::EventQOS0` events dropped on
     *         backpressure, qb-io callbacks run.
     * @details Every count is cumulative and monotonic; two snapshots give a rate. The counters
     *          belong to the core and are plain integers its thread writes, so a snapshot is
     *          always of the CALLING actor's own core, taken between two events. To see every
     *          core, ask one actor per core for its snapshot -- `qb::ask_all` over a responder on
     *          each core is the shape.
     * @code
     * // void on(qb::LoopEvent const &ev) {
     * //     if (ev.iteration % 1'000'000 == 0) {
     * //         auto const s = getCoreStats();
     * //         qb::io::cout() << "core " << getIndex() << ": " << s.events_received << " in, "
     * //                        << s.events_sent << " out, " << s.sends_blocked << " blocked" << std::endl;
     * //     }
     * // }
     * @endcode
     */
    [[nodiscard]] CoreStats getCoreStats() const noexcept;

    /**
     * @brief Get current time from the VirtualCore's perspective (nanoseconds since epoch).
     * @return `uint64_t` timestamp in nanoseconds.
     * @details This value is optimized and cached/updated by the `VirtualCore` at the beginning of each processing loop. Thus,
     * multiple calls in one event handler or `on(qb::LoopEvent const&)` invocation return the *same* timestamp (equal to
     * `qb::LoopEvent::now`).
     * @code
     * // ...
     * auto t1 = time();
     * // ... some heavy calculation ...
     * assert(t1 == time()); // true - will not assert within the same event handler execution
     * @endcode
     * @note This time is a date, for logging or stamping: measure elapsed time and deadlines on `qb::mono_now()` (Huly QB-1199).
     * @note For a continuously updating, high-precision timestamp, use `qb::unix_nanos(qb::wall_now())` from `<qb/system/time.h>`.
     * @note Inside `onInit()` the loop has not run yet: construction and `onInit()` are pass 0, so the first `time()` there
     * reads the clock and every actor initialised on that core in the same phase sees that instant. Through 3.0.0 only the
     * loop refreshed the value, so `onInit()` read a zero timestamp.
     */
    [[nodiscard]] uint64_t time() const noexcept;

    /**
     * @brief Typed wall-clock instant for the current turn — the `std::chrono` view of `time()`.
     * @return `qb::wall_time` (a `system_clock` time point) equal to `time()` nanoseconds since epoch.
     * @details Cached per loop iteration just like `time()` (stable within one handler). Prefer this
     *          over the raw `uint64_t` when working with the `std::chrono` time vocabulary.
     */
    [[nodiscard]] qb::wall_time now() const noexcept;

    /**
     * @brief Return the logical service address for tag T on a core.
     * @details This generation-zero address is resolved to the current incarnation by
     *          the receiving core. It differs from a service actor's instance `id()`.
     *          Validity does not prove that the service exists. Keep an instance id or
     *          ActorHandle when a later replacement must not become the destination.
     */
    template <typename T>
    [[nodiscard]] static ActorId getServiceId(CoreId index) noexcept;

    /**
     * @brief Get direct access to a `ServiceActor` on the **same** core.
     * @return Pointer to the service, or `nullptr` if no service of that type is registered
     *         on this core.
     * @details **Not phase-gated, and that is deliberate.** Unlike `ActorHandle::get()` /
     *          `VirtualCore::findActor()`, this hands back the pointer even while the
     *          service's own async `onInit()` is still in flight (*Activating*), and even
     *          after it has been `kill()`ed but not yet reaped — it consults neither
     *          `is_active()` nor `is_alive()`. That is what makes the common bootstrap
     *          pattern work: a service legitimately looks itself, or a peer service, up
     *          from inside its own `onInit()`, where it is mid-init by definition.
     *          The cost is on you: the service you get back may not have finished
     *          initializing. If you need that guarantee, ask it (`push` an event, or
     *          `co_await qb::ask(...)`) instead of touching its state. See the inventory
     *          table on `is_active()`.
     */
    template <typename _ServiceActor>
    [[nodiscard]] _ServiceActor *getService() const noexcept;

    // Set the event loop latency with CoreInitializer::setLatency() before starting the core.

    /**
     * @brief Read the actor's live flag.
     * @return `true` before `kill()`, `false` immediately after its first call.
     * @details `kill()` clears `_alive` before deferred removal. The core may still drain and
     *          dispose queued events, but dispatch skips this actor's handler.
     *          Reap later frees the object; this accessor reports the flag, not that phase.
     */
    [[nodiscard]] bool
    is_alive() const noexcept {
        return _alive;
    }

    /**
     * @brief Check if the actor is alive **and** fully activated.
     * @return `true` iff the actor is alive and its `onInit()` has completed successfully.
     * @details Equivalent to `is_alive() && ` *activated*. Differs from `is_alive()` only
     *          during the brief window in which an `onInit()` that performed a `co_await`
     *          is still suspended (the *Activating* phase).
     *
     * ### The Activating window — who is withheld, and who is not
     *
     * One mechanism, several surfaces, and they deliberately do **not** all behave the same.
     * This table is the inventory; read it before assuming a lookup is phase-aware.
     *
     * | Surface | Consults | Behaviour while the target is *Activating* |
     * |---|---|---|
     * | `VirtualCore::findActor<T>(id)` | `is_active()` | **withheld** — `nullptr` |
     * | `ActorHandle<T>::get()` / `operator->` / `operator*` / `ready()` / `operator bool` | `findActor` | **withheld** — `nullptr` / `false` |
     * | `is_actor_alive(id)` (→ `VirtualCore::isActorAlive`) | `is_active()` | **withheld** — `false` |
     * | `is_actor_alive_or_activating(id)` | `is_alive()`, the activation | **kept** — `true` unless it failed: for a registry of ids |
     * | `is_active()` | `_alive && _activated` | `false` |
     * | `is_alive()` | `_alive` only | `true` — it is not a phase check |
     * | `getService<T>()` (→ `VirtualCore::getService`) | *nothing* | **handed out**, by design |
     * | inbound-event dispatch gate (`VirtualCore::__receive_events__`) | `VirtualCore::_activating` membership | **deferred**, not withheld |
     * | `ActorHandle<T>::id()`, `push` / `send` / `broadcast` / `to()` | *nothing* | usable immediately |
     *
     * Three consequences worth stating outright:
     *
     * - **"Can I look this up from inside `onInit()`?"** `getService<T>()` — yes; that
     *   bootstrap pattern is exactly why it is not gated. `ActorHandle::get()` — no: it
     *   returns `nullptr` for a child that is itself still Activating. Either wait, with
     *   `co_await handle.ready_async(context())`, or just `push` to `handle.id()` and let
     *   the dispatch gate hold the event for you.
     * - **`getService<T>()` is not gated on `is_alive()` either**, so it can hand back a
     *   service that has been `kill()`ed but not yet reaped. `findActor` / `isActorAlive`
     *   filter on `is_active()`; `is_actor_alive_or_activating` keeps what may still become so.
     * - **The dispatch gate defers; it does not drop.** A unicast business event addressed
     *   to an Activating actor is byte-copied into that actor's FIFO stash and replayed in
     *   order once it activates. Three things bypass the gate: broadcasts, any `KillEvent`
     *   (so an Activating actor stays killable), and the reply to a `qb::ask` the actor
     *   itself issued from inside `onInit()` — stashing that would deadlock the init on its
     *   own reply.
     *
     * A `false` from any of these is therefore not, on its own, evidence that the actor is
     * gone; over a `co_await` in a peer's `onInit()` it may simply be early.
     */
    [[nodiscard]] bool is_active() const noexcept;

    /**
     * @}
     */

    /**
     * @name Public Member Functions
     * This part describes how to manage Actor loop callback, events registration,
     * several ways to send events and create referenced actors.
     * @{
     */

    /**
     * @brief Register a looped callback for this actor.
     * @tparam _Actor The derived actor type, which must inherit from `qb::ICallback`.
     * @param actor A reference to the derived actor instance (usually `*this`).
     * @details
     * The registered `on(qb::LoopEvent const&)` method (from `qb::ICallback`) will be called
     * by the `VirtualCore` during each of its processing loop iterations, after event processing.
     * This allows the actor to perform periodic tasks or background operations; the `LoopEvent`
     * carries per-pass context (`now`, `iteration`).
     * The callback remains active until explicitly unregistered or the actor is terminated: a killed actor ticks no
     * more, even while its `onInit()` has yet to end, and registers no callback.
     * @note Ensure the tick handler is fast and non-blocking.
     * @see qb::ICallback, qb::LoopEvent
     * @code
     * class MyPollingActor
     *   : public qb::Actor
     *   , public qb::ICallback // Must inherit from ICallback
     * {
     * public:
     *   qb::io::async::task<bool> onInit() override {
     *     registerCallback(*this); // Register self for periodic callbacks
     *     co_return true;
     *   }
     *
     *   void on(qb::LoopEvent const &loop) override {
     *     // This code will be executed periodically by the VirtualCore
     *     // pollExternalSystem();
     *     // if (checkCondition()) {
     *     //   unregisterCallback(); // Stop further callbacks
     *     // }
     *   }
     *   // ... other methods and event handlers ...
     * };
     * @endcode
     * @throws std::bad_alloc when refused the memory of the registration: nothing is registered then.
     */
    template <callback_type _Actor>
    void registerCallback(_Actor &actor) const;

    /**
     * @brief Unregister a previously registered looped callback for this actor.
     * @tparam _Actor The derived actor type.
     * @param actor A reference to the derived actor instance (usually `*this`).
     * @details
     * Stops the periodic invocation of the actor's `on(qb::LoopEvent const&)` tick handler.
     * It is safe to call this even if no callback is currently registered.
     * @note Can be called from within the tick handler to self-terminate the callback cycle,
     *       or from any event handler.
     * @code
     * // void on(MyStopEvent& event) {
     * //   unregisterCallback(*this); // Stop the periodic callback
     * // }
     * @endcode
     */
    template <callback_type _Actor>
    void unregisterCallback(_Actor &actor) const noexcept;

    /**
     * @private
     * @brief Internal method to unregister callback without type information.
     * @details This is typically called by the framework or the typed `unregisterCallback`.
     */
    void unregisterCallback() const noexcept;

    /**
     * @brief Subscribe this actor to listen for a specific event type.
     * @tparam _Event The type of event to listen for (must derive from `qb::Event`).
     * @tparam _Actor The derived actor type that implements the `on(_Event&)` handler.
     * @param actor A reference to the derived actor instance (usually `*this`).
     * @details
     * After registration, if an event of type `_Event` is sent to this actor's ID,
     * its corresponding `void on(_Event& event)` or `void on(const _Event& event)`
     * method will be invoked by the `VirtualCore`.
     * This is typically called within the actor's `onInit()` method.
     * @note The actor must have a public member function `void on(const _Event& event)` or `void on(_Event& event)`.
     * @code
     * // qb::io::async::task<bool> onInit() override {
     * //   registerEvent<MyCustomEvent>(*this);
     * //   registerEvent<AnotherEvent>(*this);
     * //   co_return true;
     * // }
     * //
     * // void on(const MyCustomEvent& event) {  handle MyCustomEvent... }
     * // void on(AnotherEvent& event) { handle AnotherEvent, can reply/forward }
     * @endcode
     * @throws std::bad_alloc when refused the memory of the subscription: nothing is subscribed then.
     */
    template <event_type _Event, actor_type _Actor>
    void registerEvent(_Actor &actor) const;

    /**
     * @brief Unsubscribe this actor from listening to a specific event type.
     * @tparam _Event The type of event to stop listening for.
     * @tparam _Actor The derived actor type.
     * @param actor A reference to the derived actor instance (usually `*this`).
     * @details
     * After this call, the actor will no longer receive new events of type `_Event`.
     * It is safe to call this for event types the actor was not subscribed to.
     * @code
     * // void on(StopListeningEvent& event) {
     * //   unregisterEvent<MyCustomEvent>(*this);
     * // }
     * @endcode
     */
    template <event_type _Event, actor_type _Actor>
    void unregisterEvent(_Actor &actor) const noexcept;

    /**
     * @private
     * @brief Internal method to unregister from an event type.
     * @tparam _Event The event type to unregister.
     * @details Typically called by the framework or the typed `unregisterEvent`.
     */
    template <typename _Event>
    void unregisterEvent() const noexcept;

    /**
     * @brief Get an EventBuilder for sending chained events to a destination actor.
     * @param dest The `ActorId` of the destination actor.
     * @return An `Actor::EventBuilder` instance associated with the destination actor.
     * @details
     * This provides a fluent interface for sending multiple events to the same actor:
     * @code
     * // ActorId target_id = GetSomeActorId();
     * // to(target_id)
     * //   .push<MyEvent1>()
     * //   .push<MyEvent2>(param1, param2)
     * //   .push<MyEvent3>(data_ptr);
     * @endcode
     * All events pushed via the builder are sent in an ordered fashion, similar to `push()`.
     * @attention
     * Multiple calls to `to(same_id)` will yield `EventBuilder` instances that operate on the
     * same underlying communication pipe to that destination. Event ordering is maintained per pipe.
     * @see Actor::EventBuilder
     */
    [[nodiscard]] EventBuilder
    to(ActorId dest) const noexcept {
        return EventBuilder{*this, dest};
    }

    /**
     * @brief Send a new event in an ordered fashion to a destination actor, returning a reference to it.
     * @tparam _Event The type of event to create and send (must derive from `qb::Event`).
     * @tparam _Args Types of arguments to forward to the `_Event` constructor.
     * @param dest The `ActorId` of the destination actor.
     * @param args Arguments to forward to the constructor of `_Event`.
     * @return A mutable reference to the constructed `_Event` object before it is sent.
     *         This allows modification of the event's members after construction but before sending.
     * @details
     * This is the primary and recommended method for sending events. Events sent using `push()`
     * to the same destination actor from the same source actor are guaranteed to be received
     * in the order they were pushed.
     * The event is queued. Its `VirtualCore` delivers it, or hands it to the destination's core, once the handler has returned.
     * Supports events with non-trivially destructible members (`std::vector`, smart pointers,
     * `qb::string<N>`): the framework runs the event's destructor exactly once, after the handler.
     * @warning **The member must be trivially RELOCATABLE — it must not hold a pointer into
     *          itself.** Cross-core delivery moves an event by raw `memcpy` (sender pipe → peer
     *          mailbox ring → receive buffer) and never runs the source destructor, so a
     *          self-referential member still addresses the *sender's* buffer after the hop.
     *          A **short `std::string` by value is exactly that on libstdc++** (its `_M_p` points
     *          at its own inline `_M_local_buf`): the handler reads reused memory and
     *          `~basic_string()` then calls `operator delete` on a pointer that never came from
     *          the heap. libc++ recomputes `data()` from `this`, so macOS never shows it and only
     *          Linux corrupts. Use `qb::string<N>` for inline text, or keep the data on the heap
     *          behind a `std::shared_ptr` / `std::unique_ptr` member. So for a `std::deque`, a
     *          `std::map`, a `std::list`, an unordered container or a `std::function`: each is tied
     *          to its address in one standard library or another.
     * @note    **Debug builds catch this for you.** Before relocating an event cross-core the
     *          engine scans it for a pointer into its own storage and aborts with a diagnostic
     *          instead of corrupting the peer (`SharedCoreCommunication::send`). It is compiled
     *          out entirely under `NDEBUG`, so a release build pays nothing — the point is to make
     *          the defect visible on the development platform, where the standard library hides
     *          it. Pinned by `RelocatablePayload.*` / `RelocatablePayloadDeathTest.*` in
     *          `system/messaging/relocatable-payload.cpp`.
     * @code
     * // ActorId target_id = GetSomeActorId();
     * // auto& my_evt = push<MyDataEvent>(target_id, initial_value);
     * // my_evt.data_field = 42; // Modify event before it's sent
     * // my_evt.message = "Hello";
     * //
     * // push<AnotherEvent>(target_id); // This will be processed by target_id after my_evt
     * @endcode
     * @note If the event type has a non-trivial destructor, the framework ensures it is called appropriately.
     * @attention **The returned reference lives until the handler or callback that obtained it
     *            returns** — not merely until the next event is queued, and not one instruction
     *            longer. The pipe is segmented: a later `push`/`send`/`broadcast` to the same
     *            destination core links a new segment when it needs room and never reallocates
     *            or compacts what an earlier push placed, so populating the event after further
     *            pushes (as the example above does with `push<AnotherEvent>`) is well-defined.
     *            The engine consumes the event only between handlers — the next receive pass for
     *            a same-core destination, the next flush for a remote one — and that is when the
     *            reference dies; a coroutine handler must therefore finish with it **before its
     *            first `co_await`**. Pinned by `SegmentedPipeContract.*` in
     *            `tests/io/unit/core/segmented-pipe.cpp` and, through the engine, by
     *            `PushReferenceStability.*` in
     *            `tests/core/system/messaging/push-reference-stability.cpp`.
     * @warning `noexcept`: an allocation failure while growing the pipe buffer or
     *          constructing the event (e.g. under OOM) cannot be reported and calls
     *          `std::terminate()`. Keep events small / allocation-light. See
     *          `qb::Pipe::push` for the full contract (applies to `send`/`broadcast` too).
     */
    template <typename _Event, typename... _Args>
    _Event &push(ActorId const &dest, _Args &&...args) const noexcept;

    /**
     * @brief Send a new event in an unordered fashion to a destination actor.
     * @tparam _Event The type of event to create and send (must derive from `qb::Event`).
     * @tparam _Args Types of arguments to forward to the `_Event` constructor.
     * @param dest The `ActorId` of the destination actor.
     * @param args Arguments to forward to the constructor of `_Event`.
     * @details
     * Events sent using `send()` are not guaranteed to be received in the order they were sent,
     * even if sent to the same destination from the same source. It hands the event to the peer's ring
     * at once instead of the pass's flush: a win for ONE lone event, a LOSS on sustained traffic; never "faster".
     * @note Trivial destructibility is a guideline here and a COMPILER-ENFORCED rule only for `qb::EventQOS0` — the one kind
     *       the flush may DROP undisposed. Prefer POD members or `qb::string`; a delivered event is disposed exactly once.
     * @code
     * // ActorId critical_service_id = GetSomeActorId();
     * // // Fire-and-forget status update, order not critical
     * // send<StatusUpdateEvent>(critical_service_id, current_status);
     * @endcode
     * @attention Use with caution. Prefer `push()` for most use cases.
     *            Misuse can lead to difficult-to-debug race conditions or logical errors if order matters.
     */
    template <typename _Event, typename... _Args>
    void send(ActorId const &dest, _Args &&...args) const noexcept;

    /**
     * @brief Construct an event locally, intended for immediate self-processing or direct calls.
     * @tparam _Event The type of event to build (must derive from `qb::Event`).
     * @tparam _Args Types of arguments to forward to the `_Event` constructor.
     * @param source The `ActorId` to be set as the source of this event (usually `this->id()`).
     * @param args Arguments to forward to the constructor of `_Event`.
     * @return A locally constructed `_Event` object.
     * @details
     * This method creates an event object but does not send it through the actor system's
     * messaging queues. It's typically used to prepare an event that will be passed directly
     * to one of the actor's own `on()` handlers or to a referenced actor's methods.
     * The `dest` field of the event will be set to `this->id()`.
     * @code
     * // // ... inside an actor method ...
     * // MyInternalEvent local_evt = build_event<MyInternalEvent>(id(), event_data);
     * // local_evt.some_flag = true;
     * // this->on(local_evt); // Directly call the event handler
     * @endcode
     * @note The lifetime of the returned event is managed by the caller.
     *       This does not involve the actor framework's event queue.
     * @throws What the event's constructor throws.
     */
    template <typename _Event, typename... _Args>
    [[nodiscard]] _Event build_event(qb::ActorId const source, _Args &&...args) const;

    /**
     * @brief Is `id` an actor that is alive and active on **this** VirtualCore? `false` for an invalid id, an actor of
     *        another core, one whose async `onInit()` is still in flight, and one that has been killed.
     * @param id The actor identifier to test.
     * @details Exact instance IDs never follow a reused slot; a logical service address checks the current
     *          incarnation. A phase question: a registry of bare ids that must keep its registrants prunes with
     *          `is_actor_alive_or_activating()`, which keeps one still in its `onInit()`.
     * @attention Same-core only: a `false` for a *remote* id is not evidence that the actor is gone -- ask the remote
     *            actor (`co_await qb::ping(...)`).
     */
    [[nodiscard]] bool is_actor_alive(ActorId id) const noexcept;
    /**
     * @brief Is `id` an actor of **this** VirtualCore that hears what is sent to it, now or once its `onInit()` completes
     *        (Huly QB-1284)?
     * @param id The actor identifier to test, or a service's logical address.
     * @details `true` for an actor from its constructor to its death: under construction, in its `onInit()`, Activating
     *          or active -- of itself too, there --, added before the engine started or at run time. `false` once it is
     *          killed, or its activation has failed (its `onInit()` returned `false` or threw, passed the activation
     *          deadline, or was sent more events than the core holds), and for an id of another core. It foretells
     *          nothing: an `onInit()` still to fail answers `true`.
     *          What a registry of bare `ActorId`s -- a subscriber list, a routing table, a worker registry -- keeps its
     *          entries by: an actor that registers itself in its `onInit()` and then awaits is Activating, and
     *          `is_actor_alive()` withholds it. The framework prunes its **own** map when an actor dies
     *          (`VirtualCore::removeActor` -> `unregisterEvents`); a user-space mirror prunes with this, as
     *          `qb::PubSub<Topic>` does. Same-core only, as `is_actor_alive()`.
     * @code
     * // std::erase_if(_registry, [this](qb::ActorId s) { return !is_actor_alive_or_activating(s); });
     * @endcode
     */
    [[nodiscard]] bool is_actor_alive_or_activating(ActorId id) const noexcept;

    /**
     * @brief Check if a given ID matches the type ID of `_Type`.
     * @tparam _Type The type to check against.
     * @param id The type ID (usually from an event or actor) to compare.
     * @return `true` if `id` is the type ID of `_Type`, `false` otherwise.
     */
    template <typename _Type>
    [[nodiscard]] inline bool
    is(uint32_t const id) const noexcept {
        return id == type_id<_Type>();
    }

    /**
     * @brief Check if a `RequireEvent` is for a specific actor type.
     * @tparam _Type The actor type to check against.
     * @param event The `RequireEvent` to inspect.
     * @return `true` if `event.type` matches the type ID of `_Type`, `false` otherwise.
     * @see qb::RequireEvent
     */
    template <typename _Type>
    [[nodiscard]] inline bool
    is(RequireEvent const &event) const noexcept {
        return event.type == type_id<_Type>();
    }

    /**
     * @brief Legacy fire-and-forget discovery of other actors of specified types.
     * @tparam _Actors Variadic template pack of actor types to discover.
     * @return `true` if the discovery ping was successfully broadcasted for all types.
     * @details
     * For each type in `_Actors`, broadcasts a `PingEvent`; live actors of that type reply with a
     * `RequireEvent`. Override `on(RequireEvent&)` and use `is<_ActorType>(event)` to identify
     * responses (a reply means alive — presence is the status).
     *
     * @note Prefer the coroutine form **`co_await qb::require<T>(ctx, timeout)`** (returns the
     *       discovered `ActorId`s directly, works inside `onInit`, no `on(RequireEvent)` boilerplate).
     * @code
     * // qb::io::async::task<bool> onInit() override {
     * //   registerEvent<qb::RequireEvent>(*this);
     * //   require<ServiceA, ServiceB>(); // discover; replies arrive after activation
     * //   co_return true;
     * // }
     * // void on(qb::RequireEvent& event) {                 // override for the legacy path
     * //   if (is<ServiceA>(event)) _service_a_id = event.getSource();
     * // }
     * @endcode
     * @see qb::require, qb::ping, qb::PingEvent, qb::RequireEvent
     */
    template <typename... _Actors>
    bool require() const noexcept;

    /**
     * @brief Broadcast an event to all actors on all cores.
     * @tparam _Event The type of event to broadcast (must derive from `qb::Event`).
     * @tparam _Args Types of arguments to forward to the `_Event` constructor.
     * @param args Arguments to forward to the constructor of `_Event`.
     * @details
     * The event will be sent to every actor currently running in the system across all `VirtualCore`s.
     * The source of the event will be this actor's ID.
     * Use `push<MyEvent>(qb::BroadcastId(core_id), ...)` to broadcast only to a specific core.
     * @code
     * // broadcast<SystemShutdownNoticeEvent>("System shutting down in 5 minutes");
     * @endcode
     * @note Ensure the event type `_Event` is appropriate for system-wide broadcast and that
     *       all potential recipient actors are registered to handle it or will ignore it safely.
     */
    template <typename _Event, typename... _Args>
    void broadcast(_Args &&...args) const noexcept;

    /**
     * @brief Reply to the source of a received event, reusing the event object.
     * @param event The event object that was received. This event will be modified
     *              (its `dest` and `source` will be swapped) and sent back to its original source.
     * @details
     * This is the most efficient way to send a response back to the sender of an event.
     * The original event object is reused, minimizing allocations and copies.
     * The `on()` handler receiving the event must take it by non-const reference (`MyEvent& event`)
     * to allow `reply()` to modify and effectively consume it.
     * @code
     * // void on(MyRequestEvent& request) { // Note: non-const reference
     * //   request.result_data = process(request.input_data);
     * //   request.status_code = 200;
     * //   reply(request); // Sends the modified MyRequestEvent back to its original source
     * // }
     * @endcode
     * @attention After calling `reply(event)`, the `event` object in the current handler
     *            should be considered consumed and no longer valid for further use or modification.
     */
    void reply(Event &event) const noexcept;

    /**
     * @brief Forward a received event to a new destination, reusing the event object.
     * @param dest The `ActorId` of the new destination actor.
     * @param event The event object that was received. This event will be modified
     *              (its `dest` will be updated to `dest`) and sent.
     *              The original `source` of the event is preserved.
     * @details
     * This is an efficient way to delegate an event to another actor without creating a new event.
     * The `on()` handler receiving the event must take it by non-const reference (`MyEvent& event`)
     * to allow `forward()` to modify and effectively consume it.
     * @code
     * // void on(WorkItemEvent& item) { // Note: non-const reference
     * //   if (item.type == WorkType::TypeA)
     * //     forward(_worker_a_id, item); // Forward to Worker A
     * //   else
     * //     forward(_worker_b_id, item); // Forward to Worker B
     * // }
     * @endcode
     * @attention After calling `forward(dest, event)`, the `event` object in the current handler
     *            should be considered consumed and no longer valid for further use or modification.
     */
    void forward(ActorId dest, Event &event) const noexcept;

    /**
     * @brief Reply to the source of a received event with `push`'s ordering, reusing the event object.
     * @param event The received event: `dest` and `source` are swapped and it is consumed, exactly as `reply()`.
     * @details
     * Across cores, `reply()` tries the peer's mailbox immediately. It can overtake earlier pushes.
     * If the mailbox is full, the reply joins the pipe. On the same core both calls use the local pipe.
     * Use `push_reply()` to queue the answer behind everything this actor pushed to that destination.
     * For a cross-core reply queued during the drain, the first flush attempt comes on the next pass.
     * A full ring can delay delivery. The answer costs the same pipe copy as a `push`.
     * Use `reply()` when the peer only needs the answer.
     * @code
     * // void on(Request &request) {                   // non-const reference
     * //   push<Prepare>(request.getSource(), ...);    // first...
     * //   push_reply(request);                      // ... then the answer, in that order at the destination
     * // }
     * @endcode
     * @attention After `push_reply(event)` the `event` object is consumed: no further use or modification.
     */
    void push_reply(Event &event) const noexcept;

    /**
     * @brief Forward a received event to a new destination with `push`'s ordering, reusing the event object.
     * @param dest The new destination; the original `source` is preserved, exactly as `forward()`.
     * @param event The received event, consumed.
     * @details The ordered sibling of `forward()`: the event keeps its place behind everything this actor
     * pushed to `dest`. The next flush tries to send them in order. See `push_reply()`.
     * @attention After `push_forward(dest, event)` the `event` object is consumed: no further use or modification.
     */
    void push_forward(ActorId dest, Event &event) const noexcept;

    // OpenApi : used for module
    /** @private */
    void send(Event const &event) const noexcept;
    /** @private */
    void push(Event const &event) const noexcept;
    /** @private */
    bool try_send(Event const &event) const noexcept;

    /**
     * @brief Get direct access to the underlying communication pipe for a destination actor.
     * @param dest The `ActorId` of the destination actor.
     * @return A `qb::Pipe` object representing the unidirectional communication channel to `dest`.
     * @details
     * This provides lower-level access to the event sending mechanism. It can be useful for
     * performance-critical scenarios, especially when sending multiple events to the same
     * destination or when needing to pre-allocate buffer space for large events using
     * `Pipe::allocated_push()`.
     * @code
     * // ActorId target_id = GetSomeActorId();
     * // qb::Pipe comm_pipe = getPipe(target_id);
     * // auto& ev1 = comm_pipe.push<MyEvent1>();
     * // // allocated_push's first argument is the TRAILING bytes reserved after the event
     * // // (sizeof(LargeEvent) is added internally) — pass 0 unless you write raw bytes past it.
     * // auto& ev2 = comm_pipe.allocated_push<LargeEvent>(0, constructor_args_for_large_event);
     * @endcode
     * @see qb::Pipe
     * @see Pipe::push
     * @see Pipe::allocated_push
     */
    [[nodiscard]] Pipe
    getPipe(ActorId dest) const noexcept {
        // Inline, through the thread's pipe table (`Pipe::__pipe_of_core__`, bound with the core): Actor.h stays
        // independent of VirtualCore.h and the 24-byte Pipe never crosses a call -- neither returned through memory
        // nor fetched by an out-of-line accessor (PipePush -13 % through such a call, -27 % here, against v3.2.1).
        const CoreId core = dest.index();
        return {*Pipe::__pipe_of_core__[core < MaxCores ? core : CoreId{0}], dest, id()};
    }

    /**
     * @brief Create a new referenced actor on the same VirtualCore and return a handle to it.
     * @tparam _Actor The concrete derived actor type to create (must inherit from `qb::Actor`).
     * @tparam _Args Types of arguments to forward to the `_Actor`'s constructor.
     * @param args Arguments to forward to the constructor of `_Actor`.
     * @return A phase-aware `qb::ActorHandle<_Actor>`. The handle's `id()` is valid immediately
     *         (even if the child's async `onInit()` is still in flight); `get()`/`operator->`
     *         resolve the actor only once it is **active** (`onInit` completed), and are
     *         `nullptr` while Activating, after a failed init, or after it died. An empty
     *         handle (`!valid()`) means creation failed or the core has entered
     *         terminal teardown; in the latter case no child constructor runs.
     * @throws std::bad_alloc when there is no memory for the actor, and whatever its constructor throws: nothing is added.
     * @details
     * Referenced actors are created on the same `VirtualCore` as the calling (parent) actor and
     * manage their own lifecycle (the parent does **not** own them). Once `valid()`, send to
     * `handle.id()` — events to a still-Activating child are stashed and replayed FIFO once it
     * activates. To touch the child directly, gate on readiness:
     * @code
     * auto helper = addRefActor<HelperActor>(cfg);   // qb::ActorHandle<HelperActor>
     * if (!helper.valid()) return;                    // creation refused during teardown
     * push<TaskEvent>(helper.id(), task_data);        // stashed if Activating
     * if (helper.ready())                             // sync-init child: ready at once
     *     helper->doSomething();
     * // async-init child: co_await helper.ready_async(context()); then helper->doSomething();
     * @endcode
     * @attention Direct method calls bypass the child's event queue; prefer `push(...)` to
     *            `handle.id()`. Never call `operator->` on a non-`ready()` handle.
     * @note Not `[[nodiscard]]`: fire-and-forget creation of a self-managing child (one you
     *       only talk to by events, or that needs no further reference) is a first-class use —
     *       discard the handle freely. Use `addRefHandle` when you specifically want the handle.
     */
    template <typename _Actor, typename... _Args>
    ActorHandle<_Actor> addRefActor(_Args &&...args) const;

    /**
     * @brief `addRefActor<T>()` marked `[[nodiscard]]` — same call, same phase-aware `qb::ActorHandle<T>`.
     * @tparam _Actor Actor type to create.
     * @tparam _Args  Constructor argument types.
     * @param args Constructor arguments.
     * @return `ActorHandle<_Actor>` — empty if creation failed.
     * @details Spell it this way when the handle is the point: the compiler then flags a dropped one.
     */
    template <typename _Actor, typename... _Args>
    [[nodiscard]] ActorHandle<_Actor>
    addRefHandle(_Args &&...args) const {
        return addRefActor<_Actor>(std::forward<_Args>(args)...);
    }

    /**
     * @name Coroutine Support
     * C++20 coroutine integration for async I/O operations.
     * @{
     */

    /**
     * @brief Launch a **detached** async coroutine in an isolated context (low-level).
     *
     * @note Prefer `spawn()` for anything bound to this actor: it is cancelled
     *       automatically when the actor is killed. Use `spawn_detached` only for
     *       fire-and-forget work that must intentionally **outlive** the actor (it is
     *       NOT cancelled on kill — it runs to completion, orphaned).
     *
     * The coroutine runs in an isolated context and cannot directly
     * access Actor state. Communication must happen via push<Event>().
     *
     * ⚠️ CRITICAL SAFETY REQUIREMENTS:
     * ================================
     * 1. **NEVER access actor member variables after co_await**
     *    - Actor may be destroyed while coroutine is suspended
     *    - Accessing `this->_member` after suspension = UNDEFINED BEHAVIOR
     *
     * 2. **Capture all data by VALUE before first co_await**
     *    - Copy everything you need from actor state BEFORE any co_await
     *    - Never capture `this` or references to actor members
     *
     * 3. **Use ONLY CoroContext after suspension**
     *    - ctx.push<Event>() is safe (events to dead actors are ignored)
     *    - ctx.id() and ctx.time() are safe
     *
     * 4. **Keep coroutines SHORT-LIVED**
     *    - Long-running coroutines increase risk of actor destruction
     *    - Prefer multiple short coroutines over one long one
     *
     * @tparam Func Coroutine function type (returns task<void>)
     * @param func Coroutine to execute
     *
     * @example ✅ SAFE Pattern
     * void on(RequestEvent& ev) {
     *     // Copy ALL needed data BEFORE spawning
     *     std::string key = ev.key;
     *     ActorId sender = ev.sender;
     *
     *     spawn_detached([key, sender](auto ctx) -> qb::io::async::task<void> {
     *         // NO access to 'this' after this point!
     *         auto reply = co_await fetch(key);  // Actor may die here
     *
     *         // ONLY use ctx after co_await
     *         ctx.template push<ResultEvent>(reply);
     *     });
     * }
     *
     * @example ❌ DANGEROUS Pattern (DO NOT USE)
     * void on(RequestEvent& ev) {
     *     spawn_detached([this](auto ctx) -> qb::io::async::task<void> {
     *         co_await sleep(100ms);  // Actor may die here
     *
     *         // ❌ CRASH: accessing this->_member after suspension!
     *         this->_member = value;  // UNDEFINED BEHAVIOR
     *     });
     * }
     */
    template <typename Func>
    void spawn_detached(Func &&func) const;

    /**
     * @brief Launch a coroutine **scoped to this actor's lifetime** (recommended).
     *
     * Like `spawn_detached`, but the coroutine is bound to a per-actor cancellation
     * scope. When the actor is killed/destroyed, the scope is cancelled: any
     * coroutine awaiting a *cancellation-aware* operation provided by
     * `ScopedCoroContext` (`ctx.sleep(...)`, `ctx.cancellation_point()`,
     * `ctx.cancellable(...)`) wakes within the next loop iteration, throws
     * `qb::io::async::cancelled_error`, and unwinds cleanly (RAII + catch run).
     *
     * This makes actor coroutines **safe and bounded by construction**: a killed
     * actor no longer leaves a coroutine blocked on a long timeout/I/O. The lambda
     * receives a `qb::ScopedCoroContext` (a superset of `CoroContext` that also
     * carries the scope token).
     *
     * The same capture discipline as `spawn_detached` still applies — **capture by
     * value, never `this`** (the scope bounds the lifetime, it does not make
     * member access after suspension legal).
     *
     * @tparam Func Coroutine function type taking a `ScopedCoroContext`, returning `task<void>`.
     * @param func Coroutine to execute.
     *
     * @code
     * void on(FetchEvent &e) {
     *     auto key = e.key;
     *     auto who = e.getSource();
     *     spawn([key, who](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
     *         co_await ctx.sleep(50ms);        // cancelled if the actor is killed
     *         ctx.push_to<ResultEvent>(who);
     *     });
     * }
     * @endcode
     * @see spawn_detached, ScopedCoroContext, qb::io::async::cancellation_token
     */
    template <typename Func>
    void spawn(Func &&func) const;

    /**
     * @brief `spawn` under a name the core's `qb::io::async::CoroutineScheduler::dump()` reports for the coroutine
     *        while it lives (since 3.3, Huly QB-71).
     * @details The name goes in the core thread's tracking table and goes with the frame; an unnamed `spawn` (this
     *          one with an empty name) stores nothing. With `set_suspension_tracking(true)` on the core's thread, the
     *          dump also says what the coroutine waits on and for how long.
     */
    template <typename Func>
    void spawn(std::string_view name, Func &&func) const;

    /// `spawn_detached` under a name the core's `CoroutineScheduler::dump()` reports (since 3.3, Huly QB-71).
    template <typename Func>
    void spawn_detached(std::string_view name, Func &&func) const;

    /**
     * @brief Obtain a cancellation-aware coroutine context bound to **this** actor.
     * @return A `ScopedCoroContext` carrying this actor's id and its per-actor
     *         cancellation scope (the scope is lazily allocated on first use).
     * @details The context whose `sleep` / `cancellation_point` / `cancellable` helpers
     *          (and `qb::ask(context(), ...)`) are cancelled when the actor is
     *          killed/destroyed — exactly the token a `spawn()` body receives, but
     *          available wherever you hold the actor, most notably **inside `onInit()`**:
     * @code
     * qb::io::async::task<bool> onInit() override {
     *   co_await context().sleep(std::chrono::milliseconds{5});
     *   co_return true;
     * }
     * @endcode
     * @note The same capture discipline applies: never capture `this` past a `co_await`.
     */
    [[nodiscard]] ScopedCoroContext context() const;

    /**
     * @brief Check if actor has active coroutines
     * @return true if any coroutines are still running
     */
    [[nodiscard]] bool
    has_active_coroutines() const {
        return active_coroutines_ && active_coroutines_->active > 0;
    }

    /**
     * @brief Whether this actor has lazily created its coroutine cancellation scope.
     * @return true once `spawn()` has been called at least once.
     */
    [[nodiscard]] bool
    has_coro_scope() const noexcept {
        return static_cast<bool>(_coro_scope);
    }

    /**
     * @brief Resolve a pending `ask` from a response event (call from `on(E&)`).
     * @tparam E A `qb::AskEvent` subtype used as the request/response envelope.
     * @param e The received event (a response carries the stamped `correlation_id`).
     * @return `true` if this actor consumed `e`: it delivered the response to a pending
     *         operation, or discarded an obsolete response to one of its own operations.
     *         `false` means an unrelated/unsolicited event to handle normally. A true result
     *         does not imply that a continuation ran (Huly QB-1104).
     * @details
     * The `ask` pattern round-trips a single event type: the asker sends it via
     * `qb::ask(ctx, ...)`, the responder fills its response fields and `reply()`s it back
     * (which preserves `correlation_id`), and the asker's `on(E&)` handler routes it here.
     * An ask the actor addressed to ITSELF (Huly QB-1100) reaches this handler twice with the
     * same id: the first arrival is the request -- `false`, so the handler answers it, also
     * when it is checked again while that handler runs (`qb::answer` after a `resolve_ask`) --
     * and the next one, whatever its form, is the answer and resolves the ask. Once that
     * exchange has ended, its remaining arrivals are consumed without user processing,
     * including a self-request that first arrives after its operation already ended.
     * @code
     * void on(MyExchange &e) { if (!resolve_ask(e)) handle_unsolicited(e); }
     * @endcode
     */
    template <typename E>
    bool resolve_ask(E &e) const noexcept;

    /**
     * @brief Get number of active coroutines
     * @return Count of running coroutines
     */
    [[nodiscard]] std::size_t
    active_coroutine_count() const {
        return active_coroutines_ ? active_coroutines_->active : 0;
    }

    /**
     * @brief Get the coroutine scheduler for this actor
     * @return Pointer to scheduler, or nullptr if not initialized
     * @private Internal use by VirtualCore for workflow integration
     */
    [[nodiscard]] qb::io::async::CoroutineScheduler *
    get_coro_scheduler() const {
        return coro_scheduler_;
    }

    /**
     * @}
     */

private:
    /**
     * @brief Coroutine scheduler pointer (shared with listener)
     *
     * Points to the listener's scheduler (not owned by actor).
     * All actors on the same VirtualCore share the scheduler for efficiency.
     *
     * SAFETY: When actor is destroyed, active_coroutines_ is checked.
     * Coroutines must NOT access actor state after suspension - they should
     * only use CoroContext to send events back to the actor.
     */
    mutable qb::io::async::CoroutineScheduler *coro_scheduler_ = nullptr;

    /**
     * @brief Shared census of active coroutines (`detail::coro_census`).
     *
     * A reference-counted cell rather than a plain member so coroutine RAII guards can
     * safely decrement even after the actor is destroyed (the last orphaned frame's
     * handle is what frees the cell). The count is NOT atomic: the actor, its frames and
     * its destruction all live on the owning core's thread — see `detail::coro_census`.
     *
     * @note Allocated on the FIRST `spawn()` / `spawn_detached()`, like `_coro_scope`
     *       below — an actor that never spawns a coroutine pays nothing. It used to be
     *       eagerly `make_shared`d in the constructor to spare the spawn
     *       path one null check, on the reasoning that a `make_shared` is negligible next
     *       to the rest of actor construction; measured on a dynamic topology
     *       (savina/fib, 57 313 actors born and dead in one window, `perf` on Linux) that
     *       allocation and its release were the single largest cost of an actor lifetime
     *       — one `malloc`, one `free` and two atomic refcount ops per actor, ~30 % of the
     *       core's time — against a predicted-not-taken branch per spawn.
     */
    mutable detail::coro_census_ref active_coroutines_{};

    /**
     * @brief Allocate `active_coroutines_` on first use (cold path of `spawn*`).
     */
    void
    __ensure_coro_counter__() const {
        if (unlikely(!active_coroutines_))
            active_coroutines_ = detail::coro_census_ref::make();
    }

    /**
     * @brief Per-actor coroutine cancellation scope (lazy, empty by default).
     *
     * Created on the first `spawn()` call only, so actors that never spawn a
     * scoped coroutine pay **zero** cost (an empty token allocates nothing). Cancelled
     * when the actor is killed/destroyed so that coroutine awaiting a cancellation-aware
     * `ScopedCoroContext` operation is unwound promptly. Captured by value into each
     * scoped coroutine frame, so its shared state safely outlives the actor.
     */
    mutable qb::io::async::cancellation_token _coro_scope{qb::io::async::null_token};

    /**
     * @brief Resolve / revalidate the cached coroutine scheduler against the TLS one.
     * @details Shared hot path of `spawn_detached` / `spawn`.
     *          `current_ptr()` is a plain thread_local load; the comparison is one cmp+jne.
     */
    void __resolve_coro_scheduler__() const; // First binding can allocate.

    /** @brief Lazily allocate the real cancellation scope on first scoped spawn. */
    void __ensure_coro_scope__() const;

    /**
     * @brief Cancel the coroutine scope if it exists (cancel-on-kill / on-destroy).
     * @details Idempotent. Called by `kill()` (promptness) and by
     *          `VirtualCore::removeActor` (catch-all for every destruction path).
     */
    void __cancel_coro_scope__() const noexcept;
};

/**
 * @class CoroContext
 * @brief Safe context for coroutines spawned via spawn_detached()
 * @ingroup Actor
 *
 * Provides a restricted interface for coroutines to interact with
 * the actor system safely after co_await points. Captures ActorId
 * by value to avoid dangling pointer if the actor is destroyed
 * while the coroutine is suspended.
 */
class CoroContext {
    ActorId actor_id_;

public:
    /**
     * @brief Construct from actor, capturing its ID by value
     * @param actor The parent actor (only used to capture ID)
     */
    explicit CoroContext(Actor const *actor)
        : actor_id_(actor->id()) {}

    /**
     * @brief Send an event to self (the spawning actor's ID)
     * @tparam _Event The event type
     * @tparam Args Event constructor arguments
     * @param args Arguments to forward to event constructor
     * @return A mutable reference to the constructed `_Event`, exactly as `Actor::push` returns
     *         it, for filling fields in place: valid until the coroutine next suspends or ends.
     */
    template <typename _Event, typename... Args>
    _Event &push(Args &&...args) const;

    /**
     * @brief Send an event to a specific destination actor
     * @tparam _Event The event type
     * @tparam Args Event constructor arguments
     * @param dest Destination actor ID
     * @param args Arguments to forward to event constructor
     * @return A mutable reference to the constructed `_Event` (see `push`); `qb::ask`'s emplace
     *         form writes the correlation id through it rather than copying a request in.
     */
    template <typename _Event, typename... Args>
    _Event &push_to(ActorId dest, Args &&...args) const;

    /**
     * @brief Broadcast an event to every actor on all cores (source = the spawning actor).
     * @tparam _Event The event type
     * @tparam Args Event constructor arguments
     * @details Mirrors `Actor::broadcast`; used e.g. by `qb::require` to fan out a discovery ping.
     */
    template <typename _Event, typename... Args>
    void broadcast(Args &&...args) const;

    /**
     * @brief Get the spawning actor's ID (captured at construction)
     * @return ActorId
     */
    [[nodiscard]] ActorId
    id() const noexcept {
        return actor_id_;
    }

    /**
     * @brief The core's cached time of day, as `Actor::time()`: a date; elapsed time is read on `qb::mono_now()`
     * @return Nanoseconds since the Unix epoch
     */
    [[nodiscard]] uint64_t time() const noexcept;
};

/**
 * @struct AskEvent
 * @ingroup Actor
 * @brief Base event for the request/response `ask` pattern.
 * @details
 * The `ask` pattern round-trips a **single** event type: `qb::ask(ctx, target, E{...}, t)`
 * sends it (the framework stamps `correlation_id`), the responder fills its response fields
 * and `reply()`s it back (which reuses the event object, preserving `correlation_id`), and
 * the asker's `on(E&)` handler routes it via `resolve_ask(e)` to resume the awaiting
 * coroutine. Derive your exchange event from `qb::AskEvent` (alias `qb::ask_event`).
 */
struct AskEvent : qb::CorrelatedEvent {
    // `correlation_id` is inherited from CorrelatedEvent (stamped by `ask()`, preserved by
    // `reply()`; do not set manually). AskEvent stays a distinct type for the request/response API.
};

namespace detail {

/**
 * @brief Type-erased pending-ask slot, stored by address in the per-core registry.
 * @details Function-pointer dispatch (no vtable) keeps it POD/allocation-friendly. Lives
 *          inside the `ask_awaiter` (which lives in the ask() coroutine frame). A null `deliver`
 *          on a taken slot marks an ask the actor addressed to ITSELF (Huly QB-1100): its delivery
 *          is parked by `ask_self_begin` and `ask_deliver` routes the slot through `ask_self_arrival`,
 *          off the plain path, which still tests the same fields. `queue` is the registry's, written
 *          by `ask_take` and read back by the release beside `owner`.
 */
struct ask_slot {
    qb::ActorId owner;
    /// The owner's free FIFO in the registry, recorded by `ask_take` (opaque: its type is private to the
    /// registry): the release pushes the entry back into it without resolving the owner's directory again.
    void *queue                                           = nullptr;
    bool  done                                            = false;
    void *self                                            = nullptr;
    void (*deliver)(void *self, qb::Event &resp) noexcept = nullptr;
};

/// Bind a correlation id to `slot`. A failed growth leaves the slot and all live bindings intact.
[[nodiscard]] std::uint64_t ask_take(qb::ActorId owner, ask_slot *slot);
/// Give the entry back. Idempotent: a released (or never taken) id is a no-op.
void ask_unregister(std::uint64_t id) noexcept;
/// True consumes a live reply or discards an obsolete reply owned by this actor; false means unrelated.
bool ask_deliver(std::uint64_t id, qb::ActorId owner, qb::Event &resp) noexcept;
/// The loop of this thread, which its first use on a thread builds.
[[nodiscard]] ev::loop_ref ask_loop();

/// What a self-ask the asker cannot make reports: see `ask_self_begin`.
inline constexpr char const *ask_self_refused = "qb::ask: an actor cannot ask itself while it is activating -- its handlers run only "
                                                "once onInit() has completed, so the request could never be answered";

/**
 * @brief Make the ask whose entry is `id` (bound to `slot`) a SELF-ask: the asker is its own target (Huly QB-1100).
 * @return `false` -- and nothing changed -- while the asker is activating (its `onInit()` running or suspended):
 *         its handlers run only once activation completes, so the request could never be answered; the sender
 *         then fails the ask at once with `ask_self_refused` instead of letting the init wait for its timeout.
 * @details Called by the senders (`ask`, `ask_stream`) only when the target is the asker, so the plain ask pays
 *          one compare for it. The request and its reply of a self-ask carry the same correlation id to the same
 *          actor: without this, `resolve_ask` matched the REQUEST and resumed the ask with it, and the handler
 *          never ran. The slot's `deliver` is parked here and set to null; `ask_self_arrival` then hands the
 *          first arrival of `id` -- the request -- to the handler, and delivers the next one, whatever its form.
 * @throws std::bad_alloc when the self-ask cannot be recorded; the slot stays bound, for its owner to unregister.
 */
[[nodiscard]] bool ask_self_begin(std::uint64_t id, ask_slot &slot);
/**
 * @brief The delivery of a taken slot whose `deliver` is null: a self-ask's (see `ask_self_begin`).
 * @return `true` when `resp` was delivered to the waiting ask; `false` for the request itself -- its first
 *         arrival, and the same event checked again while its handler runs (`qb::answer` after a
 *         `resolve_ask`) -- and for a slot that is not a self-ask's.
 * @details The answer is whatever arrives next with the id: `reply()`, `push_reply()`, a copy of the request,
 *          a freshly built event (`yield_answer`), or the request answered by another actor it was forwarded to.
 *          Cold and out of line: a plain ask never comes here.
 */
bool ask_self_arrival(std::uint64_t id, ask_slot &slot, qb::Event &resp) noexcept;

/// The event types known to carry `CorrelatedEvent::correlation_id`, one bit per 16-bit type id, for the process: a type has
/// one layout in every image and on every thread, and the bit only allows the id to be read. Its core, its owner and its
/// generation still have to match an entry of the reading thread's own table.
QB_ABI_ANCHOR inline constinit std::atomic<std::uint64_t> ask_types[1u << 10]{};
void                                                      ask_register_type(qb::Event::id_type type) noexcept;

/**
 * @brief Register an event type as ask-correlated (carries `CorrelatedEvent::correlation_id`).
 * @details Called by `qb::ask<E>` and its kin, once per exchange type. The activation dispatch gate reads the bit so that an
 *          in-flight ask **reply** can reach an actor that is still *Activating* (a `co_await qb::ask(...)` inside `onInit`)
 *          instead of being stashed — which would deadlock the init on its own reply.
 */
template <typename E>
inline void
ask_register_type() noexcept {
    static_assert(std::is_base_of_v<CorrelatedEvent, E>);
    static constinit std::atomic<bool> type_registered{false};
    if (!type_registered.load(std::memory_order_acquire)) [[unlikely]] {
        ask_register_type(qb::Event::type_to_id<E>());
        type_registered.store(true, std::memory_order_release);
    }
}

/**
 * @brief Deliver a live correlated response or discard an obsolete own response.
 * @return `true` when `dest` consumed `ev`, by delivery or obsolete-response disposal;
 *         `false` otherwise (the caller stashes / routes normally).
 * @details The type-id check guarantees `ev` derives from `AskEvent`, so reading
 *          `correlation_id` at the base subobject offset is safe. Used only by the gate.
 */
[[nodiscard]] bool ask_try_deliver_reply(qb::Event &ev, qb::ActorId dest) noexcept;

/**
 * @brief A request's deadline, kept by the core in its own clock -- no libev watcher (Huly QB-189).
 * @details Every timed request (`ask`, `ask_stream::next()`, `ping`, `require`) used to arm an `ev_timer`: a referenced
 *          active watcher for the whole wait, so `listener::has_work()` stayed true and EVERY pass of the core ran `ev_run`
 *          for the one request in flight (22 ns a pass once qev's pass reached its floor, 31 on Windows). A deadline is an
 *          intrusive node of its core's `deadline_list`: armed from the awaiter it lives in (a precise `mono_now()` read),
 *          disarmed on reply, cancel or teardown -- each reading O(1) nodes when armed in order, the equal-timeout common
 *          case, and O(log n) of the core's n deadlines at most otherwise (`detail::deadline_order`, Huly QB-1284) -- and
 *          checked by the core once per pass, against a COARSE clock first (the scheduler tick, a memory read of ~3-5 ns),
 *          against the precise one only within one tick of the earliest deadline. No watcher, no `ev_run`: `has_work()` is
 *          false on a core whose only "watcher" is a pending request. Fires on the core's thread, from the pass, outside
 *          any handler; the node is unlinked before `fire` runs, so `fire` may arm or disarm anything, itself included.
 */
struct request_deadline {
    std::uint64_t     at             = 0;       ///< monotonic ns (`qb::mono_now()`'s epoch)
    std::uint64_t     seq            = 0;       ///< the core's count of arms when armed: two deadlines of one `at` fire in it
    request_deadline *prev           = nullptr; ///< the list's previous node, or the tree's left child
    request_deadline *next           = nullptr; ///< the list's next node, or the tree's right child
    request_deadline *up             = nullptr; ///< the tree's parent, null at its root; written and read in the tree alone
    std::uint8_t      place          = 0;       ///< `detail::deadline_place`: in the list (or armed nowhere), or a red or a black tree node
    void (*fire)(void *ctx) noexcept = nullptr; ///< non-null while armed
    void *ctx                        = nullptr;
    [[nodiscard]] bool
    armed() const noexcept {
        return fire != nullptr;
    }
};

/**
 * @brief A core's request deadlines -- a `VirtualCore` member: a list of those armed in order, a tree of the others.
 * @details A member rather than a thread_local so that the pass's gate (`armed()`, read on EVERY pass of every core) is a
 *          load off the core object the pass already has in hand: measured, an out-of-line call cost ~0.5 ns a pass on
 *          g++ and an inline thread_local read ~1 ns on MSVC (its TLS access is four dependent loads), where a member
 *          load is nothing. The order is `detail::deadline_order`'s; the clocks are in Actor.cpp.
 */
struct deadline_list {
    request_deadline *first = nullptr; ///< the earliest deadline armed: the list's head or the tree's leftmost
    request_deadline *head  = nullptr; ///< the list, in order: deadlines armed with at most 4 of its own after them
    request_deadline *tail  = nullptr;
    request_deadline *root  = nullptr; ///< the tree: every other deadline
    std::uint64_t     seq   = 0;       ///< arms so far: the next arm's `request_deadline::seq`
    /// The most the precise clock can be ahead of a coarse reading: the last precise reading, less the coarse one taken
    /// beside it (modulo 2^64: the two clocks need not share an origin), plus a tick. Before the first: too far ahead to
    /// rule anything out.
    std::uint64_t lead_ns = std::uint64_t{1} << 63;
    [[nodiscard]] bool
    armed() const noexcept {
        return first != nullptr;
    }
};

/// Arm `d` on the calling thread's core to fire `fire(ctx)` once `timeout` has elapsed on that
/// core's clock. A `timeout` of zero or less fires on the next pass. Re-arming moves the node.
void deadline_arm(request_deadline &d, qb::duration timeout, void (*fire)(void *) noexcept, void *ctx) noexcept;
/// Unlink an ARMED `d` (the out-of-line half of `deadline_disarm`). Safe after the core is gone (a
/// frame destroyed at thread teardown): the node is cleared, there is no list to unlink from.
void deadline_disarm_armed(request_deadline &d) noexcept;
/// Unlink `d`. Idempotent: O(1) in the list, O(log n) in the tree; a node that is not armed -- an
/// untimed request's, the common case on the hot path -- costs the inline test and no call.
inline void
deadline_disarm(request_deadline &d) noexcept {
    if (d.armed())
        deadline_disarm_armed(d);
}
/// Whether the calling thread's core has any armed deadline (tests and diagnostics; the pass reads its own list).
[[nodiscard]] bool           deadlines_armed() noexcept;
[[nodiscard]] std::size_t    activation_slots() noexcept;                 ///< the slots a pass walks of the core's activations (tests)
[[nodiscard]] std::ptrdiff_t activation_waiters(qb::ActorId id) noexcept; ///< `id`'s waiters on its core, -1 off the table (tests)
/// The pass hook: fire every deadline of `l` at or before now. `now_ns` is a fresh `mono_now()`
/// reading the caller already made (an idle pass has one), or 0 -- then the coarse pre-check
/// decides whether the precise clock is read at all.
void deadlines_check(deadline_list &l, std::uint64_t now_ns) noexcept;
/// Nanoseconds from `now_ns` to the earliest deadline of `l`: 0 when due, the maximum when none -- what bounds a park.
[[nodiscard]] std::uint64_t deadlines_next_in(const deadline_list &l, std::uint64_t now_ns) noexcept;

/**
 * @brief A waiter on an actor's activation -- what `ActorHandle::ready_async` links into the
 *        core's *Activating* entry of the actor it waits for (Huly QB-62).
 * @details An intrusive node, like `request_deadline`: it lives in the awaiter, which lives in the
 *          waiting coroutine's frame, and the core's entry only holds the list head. Linked by
 *          `activation_wait` when the target's `onInit()` is still in flight, and fired EXACTLY
 *          ONCE -- unlinked first -- by the pass that completes that activation, with its
 *          outcome: `true` when the actor is now active, `false` when its init failed, threw,
 *          hit the activation deadline or was killed on the way. The node names what points at it, so
 *          `unlink()` takes it out of the list with no lookup, wherever the head is: in the core's
 *          table, or in the activation a pass took out of it and is ending, whose steps run user code
 *          that may destroy this frame (Huly QB-1284). `ready_async` used to poll
 *          `ready()` every millisecond through a cancellable sleep: a timer armed and disarmed a
 *          thousand times a second for a wait the core could answer the instant it flipped the
 *          actor active, and a failed init that was only ever reported by the timeout.
 */
struct activation_waiter {
    activation_waiter **link                  = nullptr; ///< what points at this node -- the head, or the `next` before it; null: unlinked
    activation_waiter  *next                  = nullptr;
    void (*fire)(void *ctx, bool ok) noexcept = nullptr;
    void *ctx                                 = nullptr;
    [[nodiscard]] bool
    linked() const noexcept {
        return link != nullptr;
    }
    /// Leaves the list it is in, O(1), and reads nothing else: idempotent, and safe once the core is gone, whose
    /// teardown unlinked what it held.
    void
    unlink() noexcept {
        if (link == nullptr)
            return; // fired, detached, or never linked: the common case on every exit path
        *link = next;
        if (next != nullptr)
            next->link = link;
        link = nullptr;
        next = nullptr;
        fire = nullptr;
        ctx  = nullptr;
    }
};

/// What `activation_wait` found on the calling thread's core.
enum class activation_state : std::uint8_t {
    active,     ///< resolved and active: nothing to wait for
    gone,       ///< not on this core, not alive, or its init already failed: it will never be
    activating, ///< `onInit()` in flight: `w` is linked and will be fired once
    starting,   ///< still being added, on the stack below the caller: in no table yet, one of the others by the next pass
};

/// Link `w` to the activation of `id` on the calling thread's core, unless there is nothing to
/// wait for -- see `activation_state`. `fire` (not null) is called once, `w` unlinked first, with the
/// outcome; `w.unlink()` before that ends the wait, and the core reads nothing of `w` any more.
[[nodiscard]] activation_state activation_wait(qb::ActorId id, activation_waiter &w, void (*fire)(void *, bool) noexcept, void *ctx) noexcept;

/// The outcome of an `ask_awaiter` (`ask_awaiter<E>::kind`), declared out of the class template so that a
/// specialization keyed by an event type a function declares holds an enumeration a probe can name (Huly QB-1284).
enum class ask_outcome { pending, ok, timed_out, cancelled, refused };

/**
 * @brief Single awaiter backing `qb::ask` — three wake sources
 *        (response / timeout / actor-scope cancel) guarded by one `done` flag.
 *
 * @details
 * Deliberately a custom awaiter rather than a composition of `with_deadline` /
 * `when_any` + `cancellable_sleep`. Those now reclaim their detached timeout/branch
 * tasks the instant a winner is decided (so they no longer leave a zombie timer per
 * in-flight ask), but each still spawns and tears down several helper coroutine frames
 * per call. On a hot request/response path this awaiter is leaner: its timeout is a
 * `request_deadline` in the core's own clock (no libev watcher, so the loop is not run for
 * it) and it is **disarmed on the spot** on response — no spawned helper at all. It lives
 * inside the `ask_operation` the caller awaits — in the CALLER's frame since QB-214, engaged
 * by `await_suspend()`, address-stable from there — and is non-movable (the registry holds it
 * by address). Its constructor TAKES the registry entry, so the operation builds it before it
 * sends, and its destructor gives the entry back on every exit path.
 */
template <typename E>
struct ask_awaiter {
    ask_slot      slot{};
    std::uint64_t id;
    qb::duration  timeout;
    /// The asker's scope token, by REFERENCE: the construction sites are `ask_operation` and
    /// `ask_emplace_operation`, whose `_ctx` member is declared before this awaiter and so outlives
    /// it. A by-value copy cost an atomic refcount pair per ask for nothing.
    const qb::io::async::cancellation_token &token;
    std::optional<E>                         result;
    std::coroutine_handle<>                  cont;
    request_deadline                         deadline{};       ///< the timeout, in the core's own clock (no `ev_timer`)
    bool                                     finished = false; ///< `finish()` ran (await_resume, else the dtor)
    /// Only a response whose move can throw may fail to reach the waiting frame.
    static constexpr bool move_may_throw = !std::is_nothrow_move_constructible_v<E>;
    struct no_failure {};
    std::conditional_t<move_may_throw, std::exception_ptr, no_failure> failure;
    using kind                                             = ask_outcome;
    kind                                           outcome = kind::pending;
    qb::io::async::cancellation_token::cancel_hook hook{}; ///< scope cancel hook; unlinked in finish().

    ask_awaiter(qb::ActorId owner, qb::duration t, const qb::io::async::cancellation_token &tok)
        : timeout(t)
        , token(tok) {
        slot.owner   = owner;
        slot.self    = this;
        slot.deliver = &ask_awaiter::deliver_thunk;
        ask_register_type<E>();
        id = ask_take(owner, &slot);
    }
    ask_awaiter(const ask_awaiter &)            = delete;
    ask_awaiter(ask_awaiter &&)                 = delete;
    ask_awaiter &operator=(const ask_awaiter &) = delete;

    [[nodiscard]] bool
    await_ready() const noexcept {
        return token.is_cancelled();
    }

    bool
    await_suspend(std::coroutine_handle<> h) { // awaiter-tracking: inner -- qb::ask's awaiters (request.h) record "ask" first
        cont = h;
        if (token.is_cancelled()) { // outcome stays `pending` → await_resume throws cancelled.
            qb::io::async::schedule_via_current(h);
            return true;
        }
        if (timeout.count() > 0)
            deadline_arm(deadline, timeout, &ask_awaiter::on_timeout, this);
        // Bare `this`: `finish()` unlinks the hook before this frame can go away, and the token
        // detaches a hook before firing it, so an unlinked hook never fires — even from inside
        // `cancel()`'s walk (see `cancellation_token::cancel`). An embedded list node, not an
        // `on_cancel` std::function: nothing allocated and nothing scanned, per ask.
        hook.fire = &ask_awaiter::on_cancel_hook;
        hook.ctx  = this;
        token.link(hook);
        return true;
    }

    E
    await_resume() {
        finish();
        if constexpr (move_may_throw)
            if (failure) // the response could not move into the waiting frame
                std::rethrow_exception(failure);
        switch (outcome) {
            case kind::ok:
                return std::move(*result);
            case kind::timed_out:
                throw qb::io::async::timeout_error();
            default: // pending (entry-cancelled), cancelled, or a refused self-ask
                if (outcome == kind::refused)
                    throw std::logic_error(ask_self_refused);
                throw qb::io::async::cancelled_error();
        }
    }

    /// A self-ask `ask_self_begin` refused (the asker is activating): nothing was sent; resumes at once, through
    /// the scheduler, and `await_resume()` throws `std::logic_error` (`ask_self_refused`).
    void
    refuse(std::coroutine_handle<> h) noexcept {
        cont    = h;
        outcome = kind::refused;
        qb::io::async::schedule_via_current(h);
    }

    ~ask_awaiter() {
        if (finished)
            return;
        // The asker is destroyed as it waits, and a timeout or a cancel may have queued it already: a `task` takes its
        // own frame out of the queue, a program's coroutine leaves it to the wait.
        if (cont)
            qb::io::async::forget_frame_if_current(cont);
        finish();
    }

private:
    void
    finish() noexcept {
        // Runs from `await_resume()` and again from the destructor; the second pass is this
        // byte, not a second out-of-line trip through the registry (measured on the profile).
        if (finished)
            return;
        finished = true;
        ask_unregister(id);
        // Unlink the scope cancel hook so a long-lived actor scope token does not retain one
        // dead node per `qb::ask` for the actor's whole life (idempotent, O(1)).
        hook.unlink();
        // The deadline lives in this awaiter (which lives in the ask() coroutine frame): unlink
        // it before the frame can go away. Idempotent -- a fired deadline is already unlinked.
        deadline_disarm(deadline);
    }

    // The reply's path: `resolve_ask(e)` in the asker's own handler -> `ask_deliver` -> here, on the
    // asker's core, inside the pass that routed the reply. The waiting frame is resumed RIGHT
    // HERE rather than queued for the scheduler: the queue cost a hash-set insert on this side, a
    // hash-set erase and a queue pop in `run_ready()`, and the resume itself only happened in the
    // NEXT pass's io phase -- one extra core pass on every request/reply. Measured on a one-core
    // ask loop (qb-vs-others `tools/probes/ask-cost.cpp`, i9-12900K / WSL2 g++-14) the round
    // trip went 54 -> 47 ns against a plain push/reply round trip of 24 (Huly QB-185).
    // Resuming inline is the same shape the task's own completion already uses (its
    // final_suspend transfers to the continuation symmetrically): the frame runs until its next
    // suspension and control comes back here; any coroutine the chain completes has its frame
    // destroyed by whoever owns it, which the scheduler defers, so nothing on this stack is freed
    // under it -- EXCEPT this awaiter itself. It lives in the `ask_operation` temporary of the
    // frame that `cont` runs: `await_resume()` moves the value out and the end of the caller's
    // full expression destroys the operation, this object with it, before `resume()` returns.
    // Hence nothing of `me` is read after the resume, and `ask_deliver` touches neither the slot
    // nor the awaiter after the thunk. The cancel and timeout paths below keep going through the
    // scheduler: they run from a token callback or a timer, not from the actor's handler.
    static void
    deliver_thunk(void *self, qb::Event &resp) noexcept {
        auto *me = static_cast<ask_awaiter *>(self);
        if (me->slot.done)
            return;
        me->slot.done = true;
        me->outcome   = kind::ok;
        if constexpr (move_may_throw) {
            try {
                me->result.emplace(std::move(static_cast<E &>(resp)));
            } catch (...) {
                me->failure = std::current_exception();
            }
        } else
            me->result.emplace(std::move(static_cast<E &>(resp)));
        if (const auto h = me->cont; h) { // bound in await_suspend, before any reply can be routed
            // No drain is on the stack: the mark says a coroutine of this thread is executing, so a teardown reached
            // from it -- `exit()` in its body -- destroys no frame under it (Huly QB-1246).
            qb::io::async::detail::inline_resume_scope resuming;
            h.resume(); // `me` may be gone when this returns: see above
        }
    }

    static void
    on_cancel_hook(void *self) noexcept {
        auto *me = static_cast<ask_awaiter *>(self);
        if (!me->slot.done) {
            me->slot.done = true;
            me->outcome   = kind::cancelled;
            qb::io::async::schedule_via_current(me->cont);
        }
    }

    // Fired by the core's pass (`deadlines_check`), outside any handler; the node is already
    // unlinked. Keeps going through the scheduler, like the cancel path: nothing on this stack
    // owns the frame.
    static void
    on_timeout(void *self) noexcept {
        auto *me = static_cast<ask_awaiter *>(self);
        if (me && !me->slot.done) {
            me->slot.done = true;
            me->outcome   = kind::timed_out;
            qb::io::async::schedule_via_current(me->cont);
        }
    }
};

/**
 * @brief The awaiter behind `ActorHandle::ready_async` -- three wake sources (the activation
 *        completing / the timeout / the waiting actor's scope cancelled), the shape of
 *        `ask_awaiter` (Huly QB-62).
 * @details Lives in the `ready_async` coroutine frame (address-stable, non-movable: the core's
 *          waiter list and the core's deadlines hold it by address). `await_ready` asks the core
 *          what the target is: an active actor or one that will never be answers at once,
 *          without suspending; an Activating one links the waiter and the coroutine suspends.
 *          The timeout is a `request_deadline` in the core's own clock -- no `ev_timer`, no
 *          `ev_run` for it -- and the scope hook is the same embedded node `qb::ask` uses. Every
 *          exit path (resume, timeout, cancel, a frame destroyed without resuming) goes through
 *          `finish()`, which unlinks all three -- the waiter whatever step the core is at with that
 *          activation -- so nothing in the core points at a frame that is gone. The three wake paths
 *          resume through the scheduler: they run from the
 *          pass or from a token callback, never from a handler that owns this frame.
 */
struct activation_awaiter {
    static constexpr char const *qb_suspension_kind = "actor ready"; ///< suspension tracking (coroutine/tracking.h)

    qb::ActorId                                    target;
    qb::duration                                   timeout;
    const qb::io::async::cancellation_token       &token; ///< the waiter's scope, by reference (lives in the same frame)
    std::coroutine_handle<>                        cont;
    activation_waiter                              waiter{};
    request_deadline                               deadline{};
    qb::io::async::cancellation_token::cancel_hook hook{};
    enum class kind : std::uint8_t { pending, ready, not_ready, cancelled, starting } outcome = kind::pending;
    bool finished                                                                             = false;

    activation_awaiter(qb::ActorId t, qb::duration to, const qb::io::async::cancellation_token &tok) noexcept
        : target(t)
        , timeout(to)
        , token(tok) {}
    activation_awaiter(const activation_awaiter &)            = delete;
    activation_awaiter(activation_awaiter &&)                 = delete;
    activation_awaiter &operator=(const activation_awaiter &) = delete;

    [[nodiscard]] bool
    await_ready() noexcept {
        if (token.is_cancelled()) // outcome stays `pending` -> await_resume throws cancelled
            return true;
        switch (activation_wait(target, waiter, &activation_awaiter::on_activation, this)) {
            case activation_state::active:
                outcome = kind::ready;
                return true;
            case activation_state::gone:
                outcome = kind::not_ready;
                return true;
            case activation_state::activating:
                return false; // linked: the pass that completes the activation fires us
            case activation_state::starting:
                outcome = kind::starting; // `false`, and the caller asks again on the next pass
                return true;
        }
        return true;
    }

    void
    await_suspend(std::coroutine_handle<> h) noexcept {
        ::qb::io::async::detail::track_suspension(h.address(), qb_suspension_kind);
        cont = h;
        if (timeout.count() > 0)
            deadline_arm(deadline, timeout, &activation_awaiter::on_timeout, this);
        hook.fire = &activation_awaiter::on_cancel_hook;
        hook.ctx  = this;
        token.link(hook);
    }

    bool
    await_resume() {
        finish();
        switch (outcome) {
            case kind::ready:
                return true;
            case kind::not_ready:
            case kind::starting:
                return false;
            default: // pending (entry-cancelled) or cancelled
                throw qb::io::async::cancelled_error();
        }
    }

    ~activation_awaiter() {
        finish();
    }

private:
    void
    finish() noexcept {
        if (finished)
            return;
        finished = true;
        waiter.unlink();
        hook.unlink();
        deadline_disarm(deadline);
    }

    // Fired by the pass that completed the target's activation (`__pump_activations__`), or by
    // the teardown that dropped it; the node is already unlinked.
    static void
    on_activation(void *self, bool const ok) noexcept {
        auto *me = static_cast<activation_awaiter *>(self);
        if (me->outcome != kind::pending)
            return;
        me->outcome = ok ? kind::ready : kind::not_ready;
        qb::io::async::schedule_via_current(me->cont);
    }

    // Fired by the core's pass (`deadlines_check`), outside any handler; the node is already
    // unlinked. The documented contract: `false` when the actor did not become active in time.
    static void
    on_timeout(void *self) noexcept {
        auto *me = static_cast<activation_awaiter *>(self);
        if (me->outcome != kind::pending)
            return;
        me->outcome = kind::not_ready;
        qb::io::async::schedule_via_current(me->cont);
    }

    static void
    on_cancel_hook(void *self) noexcept {
        auto *me = static_cast<activation_awaiter *>(self);
        if (me->outcome != kind::pending)
            return;
        me->outcome = kind::cancelled;
        qb::io::async::schedule_via_current(me->cont);
    }
};

} // namespace detail

/**
 * @class ScopedCoroContext
 * @brief Context for coroutines spawned via `Actor::spawn()`.
 * @ingroup Actor
 *
 * A superset of `CoroContext`: it carries the spawning actor's `ActorId` **and** its
 * per-actor cancellation scope (`qb::io::async::cancellation_token`). Its `sleep`,
 * `cancellation_point` and `cancellable` helpers route that token, so a coroutine that
 * only awaits these is **automatically cancelled when the actor is killed/destroyed**
 * (it throws `qb::io::async::cancelled_error` and unwinds). Inherits the safe
 * `push` / `push_to` / `id` / `time` surface from `CoroContext`.
 *
 * @note Still **never capture `this`** — the scope bounds the coroutine's lifetime but
 *       does not legalize actor-member access after a `co_await`.
 */
class ScopedCoroContext : public CoroContext {
    qb::io::async::cancellation_token _scope;

public:
    /**
     * @brief Construct from actor + its cancellation scope.
     * @param actor The spawning actor (only its id is captured, via CoroContext).
     * @param scope The actor's coroutine cancellation token (copied by value).
     */
    ScopedCoroContext(Actor const *actor, qb::io::async::cancellation_token scope)
        : CoroContext(actor)
        , _scope(std::move(scope)) {}

    /** @brief The actor's cancellation scope token (cancelled on kill/destroy). */
    [[nodiscard]] const qb::io::async::cancellation_token &
    token() const noexcept {
        return _scope;
    }

    /** @brief True once the actor scope has been cancelled (e.g. the actor was killed). */
    [[nodiscard]] bool
    cancelled() const noexcept {
        return _scope.is_cancelled();
    }

    /**
     * @brief Derive a child token linked to the actor scope.
     * @return A fresh token that is cancelled whenever the actor scope is cancelled.
     * @details Use it to scope a sub-operation that can also be cancelled independently
     *          (cancel the child without affecting the actor scope).
     */
    [[nodiscard]] qb::io::async::cancellation_token
    child_token() const {
        return qb::io::async::detail::linked_child_token(_scope);
    }

    /**
     * @brief Cancellation-aware sleep: wakes immediately if the actor scope is cancelled.
     * @param d Duration to sleep.
     * @return An awaitable `task<void>` throwing `cancelled_error` on cancellation.
     */
    [[nodiscard]] qb::io::async::task<void>
    sleep(qb::duration d) const {
        return qb::io::async::cancellable_sleep(d, _scope);
    }

    /**
     * @brief Cooperative cancellation point: yields to the scheduler, then throws
     *        `cancelled_error` if the actor scope was cancelled meanwhile.
     * @return An awaiter that yields to other ready coroutines. A queued KillEvent can still wait.
     *         Between compute steps use `co_await ctx.sleep(d)` with `d > 0` to let the core handle events.
     */
    [[nodiscard]] qb::io::async::yield_awaiter
    cancellation_point() const {
        return qb::io::async::yield_or_cancel(_scope);
    }

    /**
     * @brief Suspend until the actor scope is cancelled, then throw `cancelled_error`.
     * @return An awaiter; `co_await ctx.until_cancelled();` parks a coroutine that has no
     *         other work to do until its actor is killed (no timer/helper allocated).
     */
    [[nodiscard]] qb::io::async::cancellation_awaiter
    until_cancelled() const {
        return qb::io::async::check_cancelled(_scope);
    }

    /**
     * @brief Wrap any `task<T>` so it is cancelled together with the actor scope.
     * @tparam T Result type of the wrapped task.
     * @param t The task to make cancellable.
     * @return A cancellable operation awaitable.
     */
    template <typename T>
    [[nodiscard]] auto
    cancellable(qb::io::async::task<T> &&t) const {
        return qb::io::async::make_cancellable(std::move(t), _scope);
    }

    /**
     * @brief `qb::io::async::offload(fn, args...)` scoped to the actor: run `fn(args...)` on the
     *        offload pool, and wake at once with `cancelled_error` if the actor is killed meanwhile.
     * @param fn   A callable; copied (decayed) here and destroyed on the pool thread after the call.
     * @param args Its arguments; copied (decayed) here, moved into the call.
     * @return An awaitable yielding the callable's result (or rethrowing its exception) on this
     *         actor's core -- or throwing `qb::io::async::cancelled_error` once the actor is killed.
     * @details A call cannot be interrupted: a killed actor's call runs to its end on the pool, and
     *          its result is destroyed on this core, never handed to anyone. What the kill changes is
     *          the WAIT: the coroutine unwinds now, not when the call returns. The bare
     *          `qb::io::async::offload` keeps waiting through a kill, as a bare `sleep` does. The rules
     *          of `offload` apply: values in and out, and the callable touches nothing of the actor or
     *          its core -- it runs on another thread (qb/io/async/coroutine/offload.h).
     * @code
     * spawn([](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
     *     const auto h = co_await ctx.offload(
     *         [](std::uint64_t x) {   // a CPU-bound loop, on a pool thread: the core runs on meanwhile
     *             for (int i = 0; i < 10'000'000; ++i)
     *                 x = x * 6364136223846793005ULL + 1442695040888963407ULL;
     *             return x;
     *         },
     *         std::uint64_t{42});
     *     qb::io::cout() << "hash " << h << '\n';   // back on this core, the actor alive
     * });
     * @endcode
     */
    template <typename F, typename... Args>
    [[nodiscard]] auto
    offload(F &&fn, Args &&...args) const {
        return cancellable(
            qb::io::async::detail::offload_as_task(qb::io::async::detail::make_offload_job(std::forward<F>(fn), std::forward<Args>(args)...)));
    }
};

/**
 * @brief Definition of `Actor::context()` — deferred until `ScopedCoroContext` is complete.
 * @details Lazily allocates the per-actor cancellation scope (so a kill during an
 *          in-flight `onInit()` / `spawn()` unwinds it) and returns a context bound to
 *          this actor's id + scope. Mirrors what `spawn()` builds for its coroutine body.
 */
inline ScopedCoroContext
Actor::context() const {
    __ensure_coro_scope__();
    return ScopedCoroContext(this, _coro_scope);
}

/**
 * @class Service
 * @brief Internal base class for services.
 * @ingroup Actor
 * @details Services are special actors, often used as singletons within a core.
 */
class Service : public Actor {
public:
    explicit Service(ServiceId const sid) noexcept;
};

/**
 * @class ServiceActor
 * @ingroup Actor
 * @brief SingletonActor base class, ensuring one instance per VirtualCore per Tag.
 * @tparam Tag A unique, **complete** struct Tag identifying the service type. Write
 *             `struct MyTag {};` first: `ServiceActor<struct MyTag>` only *declares* the tag,
 *             and since 3.0 the service index reaches `typeid(Tag)`, so an incomplete tag is a
 *             compile error in every build mode.
 * @details One instance per VirtualCore per Tag, with the same service id on every core. The id is drawn once,
 * when Tag registers -- at static initialisation for every tag the program names -- and a tag whose first
 * registration comes while a VirtualCore is alive (an image loaded mid-run) is REFUSED: its id is NotFound,
 * with a CRIT log and, in a debug build, an assert. Register service tags before `Main::start` (Huly QB-1007).
 */
template <typename Tag>
class ServiceActor : public Service {
    // ServiceIndex is how Tag registers at static initialisation. It holds 0 until its (unordered) dynamic initialiser
    // has run, so only `Actor::registerIndex<Tag>()` reads it, as a cache it checks for 0; every other reader asks that.
    friend class Actor;
    static const ServiceId ServiceIndex;

public:
    ServiceActor()
        : Service(Actor::registerIndex<Tag>()) {}
};

/**
 * @class ActorHandle
 * @ingroup Actor
 * @brief Type-safe, phase-aware handle to a referenced actor hosted on the **same** VirtualCore.
 *
 * @tparam _Actor Concrete actor type this handle resolves to.
 *
 * @details
 * `addRefActor<T>()` returns an `ActorHandle<T>` (the alias `RefActorHandle<T>` is retained for
 * source compatibility). The handle captures the `ActorId` at creation and resolves the live
 * pointer **on demand** through `VirtualCore::findActor<T>()`, so it never hands back a dangling
 * pointer: `get()` is *phase-aware* and returns `nullptr` while the actor is still **Activating**
 * (its async `onInit()` is in flight), after a failed init, or once it has been destroyed.
 *
 * Callers can:
 * - Check `valid()` before sending via `id()` — an accepted child has a valid id immediately,
 *   even while it is still Activating (events to it are stashed and replayed FIFO once active;
 *   events to ids whose actors have died are dropped by the router).
 * - Safely dereference via `get()` / `operator->()` / `operator*()`, which re-query
 *   `VirtualCore::_handler` and return the pointer only for an **active** actor (`is_active()`).
 * - Wait for an async-init child with `ready()` (sync) or `co_await ready_async(ctx)` (async).
 *
 * This is the *gated* side of the lookup surface; `Actor::getService<T>()` is the ungated one
 * (it hands out an Activating service on purpose). The table on `qb::Actor::is_active()` is the
 * inventory of which is which.
 *
 * Thread-model: must only be dereferenced from the owning VirtualCore's worker
 * thread (the same thread that created the referenced actor). Cross-thread use
 * is a logic error and is asserted on in debug builds.
 */
template <typename _Actor>
class ActorHandle {
    ActorId _id;
    _Actor *_cached = nullptr;

    static qb::io::async::task<bool>
    ready_async_impl(ActorId target, ScopedCoroContext ctx, qb::duration timeout) {
        for (;;) {
            detail::activation_awaiter aw{target, timeout, ctx.token()};
            if (co_await aw)
                break;
            if (aw.outcome != detail::activation_awaiter::kind::starting)
                co_return false;
            // Waited for from its own constructor, or from what runs before its `onInit()` first suspends: the next pass
            // finds it added, or gone. What this round takes comes off the timeout.
            auto const begun = qb::mono_now();
            co_await ctx.cancellation_point();
            if (timeout.count() > 0) {
                timeout -= std::chrono::duration_cast<qb::duration>(qb::mono_now() - begun);
                if (timeout.count() <= 0)
                    co_return false;
            }
        }
        ActorHandle snapshot;
        snapshot._id = target;
        co_return snapshot.get() != nullptr;
    }

public:
    ActorHandle() noexcept = default;

    /**
     * @brief Wrap a pointer returned by `VirtualCore::addReferencedActor<_Actor>(...)`.
     * @param actor Pointer to an actor on the current VirtualCore (may be nullptr, and may
     *        be one whose async `onInit()` is still in flight — see `ready()`).
     */
    explicit ActorHandle(_Actor *actor) noexcept
        : _id(actor ? actor->id() : ActorId{})
        , _cached(actor) {}

    /**
     * @brief The ActorId of the referenced actor (may be invalid).
     * @details Valid the instant `addRefActor` returns — **even while the actor is still
     *          Activating** — so it is always safe to `push()` to `id()` (the dispatch gate
     *          stashes the event until the actor becomes active and replays it FIFO).
     */
    [[nodiscard]] ActorId
    id() const noexcept {
        return _id;
    }

    /** @brief True iff constructed with a non-null actor (allocation/append succeeded). */
    [[nodiscard]] bool
    valid() const noexcept {
        return _id.is_valid();
    }

    /**
     * @brief Phase-aware pointer accessor.
     * @return The actor pointer iff it is resolved **and** `is_active()` (its `onInit()` has
     *         completed) on the current VirtualCore; otherwise `nullptr` — i.e. nullptr while
     *         the actor is still Activating, and after it has Failed / been destroyed.
     */
    [[nodiscard]] _Actor *get() const noexcept;

    /** @brief True iff the actor is resolved and active (== `get() != nullptr`). */
    [[nodiscard]] bool
    ready() const noexcept {
        return get() != nullptr;
    }

    /**
     * @brief Suspend until the referenced actor becomes active (or the timeout elapses).
     * @param ctx A cancellation-aware context (e.g. the caller's `context()`), so a kill of
     *            the waiting actor unwinds this await cleanly.
     * @param timeout Maximum time to wait. Defaults to 5 s (the activation-deadline scale).
     * @return `true` once the actor is `ready()`; `false` if it did not become active in time,
     *         or as soon as it is known that it never will (its async init returned `false`,
     *         threw, hit the activation deadline, or the actor was killed while Activating).
     *         Safe to call when already active (returns at once, without suspending).
     * @details Lets a parent block on an async-init child before using it:
     * @code
     * auto child = addRefActor<DbWorker>(dsn);
     * push<Warmup>(child.id());             // safe now — stashed until active
     * if (co_await child.ready_async(context())) child->serve();
     * @endcode
     *          Event-driven (Huly QB-62): the waiting coroutine is resumed by the core pass that
     *          completes the child's activation -- after the child's stashed events have been
     *          replayed, so the child is caught up when the parent runs -- not by a 1 ms poll of
     *          `ready()`. A failed init is therefore reported the moment it fails, where the
     *          poll only ever reported it through the timeout. The timeout is a
     *          `request_deadline` in the core's own clock, like `qb::ask`'s; a kill of the
     *          waiting actor throws `cancelled_error` out of the await.
     */
    [[nodiscard]] qb::io::async::task<bool>
    ready_async(ScopedCoroContext ctx, qb::duration timeout = std::chrono::seconds{5}) const {
        // Snapshot while this handle is alive, before the lazy coroutine frame starts.
        return ready_async_impl(_id, std::move(ctx), timeout);
    }

    /** @brief `get()` asserted ready in debug builds (deref-when-ready). */
    [[nodiscard]] _Actor *
    operator->() const noexcept {
        auto *p = get();
        assert(p && "ActorHandle dereferenced while not active (Activating / Failed / destroyed)");
        return p;
    }

    /** @brief Dereference (undefined unless `ready()`). */
    [[nodiscard]] _Actor &
    operator*() const noexcept {
        auto *p = get();
        assert(p && "ActorHandle dereferenced while not active (Activating / Failed / destroyed)");
        return *p;
    }

    /** @brief `== ready()`. */
    explicit
    operator bool() const noexcept {
        return get() != nullptr;
    }
};

/**
 * @brief Backward-compatible alias for the pre-async-init name.
 * @details `qb::ActorHandle<T>` is the canonical name now that the handle is phase-aware
 *          (its `get()` resolves only an *active* actor). `RefActorHandle` is retained so
 *          existing code keeps compiling.
 */
template <typename _Actor>
using RefActorHandle = ActorHandle<_Actor>;

/**
 * @interface IActorFactory
 * @brief Interface for actor factory classes.
 * @ingroup Actor
 * @details Used internally by the framework to abstract actor construction.
 */
class IActorFactory {
    ActorId _reserved_id;

protected:
    explicit IActorFactory(ActorId id = {}) noexcept
        : _reserved_id(id) {}

public:
    virtual ~IActorFactory() = default;
    /**
     * @brief Creates an actor instance.
     * @return Pointer to the created Actor.
     */
    virtual Actor *create() = 0;
    [[nodiscard]] ActorId
    reserved_id() const noexcept {
        return _reserved_id;
    }
    /**
     * @brief Checks if the factory creates a service actor.
     * @return True if it creates a service actor, false otherwise.
     */
    [[nodiscard]] virtual bool isService() const = 0;
};

/**
 * @class ActorProxy
 * @brief Internal helper class for actor type and name management.
 * @ingroup Actor
 * @details Provides mechanisms for setting and retrieving type information for actors,
 *          primarily used by the actor factory system.
 */
class ActorProxy {
protected:
    ActorProxy() = default;
    template <typename _Type>
    static void
    setType(Actor &actor) {
        actor.id_type = ActorProxy::getType<_Type>();
    }
    template <typename _Type>
    static void
    setName(Actor &actor) {
        actor.name = ActorProxy::getName<_Type>();
    }

public:
    template <typename _Type>
    static auto
    getType() {
        return type_id<_Type>();
    }
    /**
     * @brief Demangled type name for `_Type`, valid for the whole program.
     * @tparam _Type The type to name.
     * @return A NUL-terminated string that is never freed — safe to store in a bare
     *         `const char *` and to read at any time, from any thread, including during
     *         static destruction.
     * @details
     * The returned pointer is what `setName`/`setTypeInfo` park in `Actor::name`, and
     * `Actor::getName()` builds a `std::string_view` straight from it. Both
     * `operator<<(…, Actor const&)` overloads read it — including the one
     * `VirtualCore::removeActor()` streams (`QB_LOG_INFO("Delete " << *actor)`), which is
     * live whenever logging is compiled in.
     *
     * That pointer therefore has to outlive every reader, and the engine offers no
     * guarantee that it does the reverse: `qb::Main` joins its workers in `~Main`, but a
     * `Main` that outlives `main()` — or one parked on a detached thread, the shape four
     * tests in this suite use — is still turning when the `__cxa_atexit` chain fires.
     *
     * So the cache is **deliberately immortal**: `abi::__cxa_demangle` returns heap, and
     * that heap is handed to a `static const char *const` that has no destructor, hence no
     * `__cxa_atexit` registration and no release at static-destruction time. Holding it in
     * a `static std::unique_ptr<char, void(*)(void*)>` instead — as this did before 3.0 —
     * registered a `free()` that ran on the main thread, at an exit-time position nothing
     * about the engine controls, turning every still-live reader into a use-after-free
     * (proven in `unit/core/actor-name-lifetime.cpp`). A mutex would not help: the storage
     * has to be there, not merely be accessed under a lock.
     *
     * Cost: one allocation per *type*, bounded by the number of actor types in the program
     * and never repeated. It is not a leak LeakSanitizer reports either — `res` is a static
     * root holding the block, so the block stays reachable. This is exactly the contract the
     * non-`__GNUC__` branch below has always had (`typeid(T).name()` is a link-time constant
     * address), and the one `Event.h` documents for its own type-name registry.
     */
    template <typename _Type>
    static const char *
    getName() {
#ifdef __GNUC__
        static const char *const res = [] {
            char *const demangled = abi::__cxa_demangle(typeid(_Type).name(), nullptr, nullptr, nullptr);
            // A demangle failure used to hand back nullptr, which `Actor::getName()` then
            // fed to a std::string_view (UB). The mangled name is a poorer label but a
            // valid, equally immortal one.
            return demangled ? static_cast<const char *>(demangled) : typeid(_Type).name();
        }();

        return res;
#else
        return typeid(_Type).name();
#endif
    }

    /**
     * @brief Set both the type id and demangled name of an actor in one call.
     * @tparam _Type The concrete actor type.
     * @param actor The actor instance whose metadata should be populated.
     * @details
     * Convenience public helper so non-friend code paths (e.g. `VirtualCore::addReferencedActor`)
     * can consistently tag actors with their concrete type without duplicating the
     * `setType`/`setName` access pattern. Grants both operations via a single call.
     */
    template <typename _Type>
    static void
    setTypeInfo(Actor &actor) {
        actor.id_type = ActorProxy::getType<_Type>();
        actor.name    = ActorProxy::getName<_Type>();
    }
};

// ======= Utility: detect std::reference_wrapper<T> =========

template <template <typename...> class Template, typename T>
struct is_specialization_of : std::false_type {};

template <template <typename...> class Template, typename... Args>
struct is_specialization_of<Template, Template<Args...>> : std::true_type {};

/**
 * @concept string_literal
 * @brief Concept for string literal types (const char[N])
 * @ingroup Concepts
 * @tparam T Type to check
 */
template <typename T>
concept string_literal = std::is_array_v<T> && std::is_same_v<std::remove_extent_t<T>, const char>;

/**
 * @concept reference_wrapper_type
 * @brief Concept for std::reference_wrapper types
 * @ingroup Concepts
 * @tparam T Type to check
 */
template <typename T>
concept reference_wrapper_type = is_specialization_of<std::reference_wrapper, std::decay_t<T>>::value;

/**
 * @struct actor_factory_param
 * @brief Utility struct for processing actor factory constructor arguments
 * @details
 * C++20: uses concepts and explicit specializations instead of nested std::conditional_t.
 * Handles reference wrappers, string literals, and other types for actor constructors.
 *
 * @tparam T The original parameter type to process
 * @ingroup Actor
 */
template <typename T>
struct actor_factory_param {
    /** @brief Type with references removed */
    using no_ref = std::remove_reference_t<T>;

    /** @brief Whether the type is a reference wrapper */
    static constexpr bool is_ref_wrapper = reference_wrapper_type<no_ref>;

    /** @brief The resulting type after transformation */
    // Modern C++: using constexpr if chain in the using declaration is not possible,
    // so we keep the std::conditional_t structure but with cleaner concept-based checks
    using type = std::conditional_t<is_ref_wrapper,
                                    no_ref, // Keep ref_wrapper untouched
                                    std::conditional_t<string_literal<T>,
                                                       std::string,    // string literals → std::string
                                                       std::decay_t<T> // fallback
                                                       >>;
};

/**
 * @brief Utility function for forwarding and transforming arguments to actor factory
 * @details
 * This function properly forwards arguments to the actor factory, handling special cases:
 * - String literals are converted to std::string
 * - Reference wrappers are preserved as-is
 * - Other types are forwarded with their original value categories
 *
 * @tparam T The type of the argument to forward
 * @param val The value to forward
 * @return The transformed and properly forwarded value
 * @ingroup Actor
 */
/**
 * @brief Utility function for forwarding and transforming arguments to actor factory
 * @details
 * C++20: uses string_literal concept for cleaner type checking.
 *
 * @tparam T The type of the argument to forward
 * @param val The value to forward
 * @return The transformed and properly forwarded value
 * @ingroup Actor
 */
template <typename T>
[[nodiscard]] inline auto
actor_factory_forward(T &&val) {
    // C++20: use concept for direct type checking instead of std::is_same_v
    if constexpr (string_literal<T>) {
        return std::string(std::forward<T>(val)); // copy literal to std::string
    } else {
        return std::forward<T>(val); // forward all others
    }
}

/**
 * @brief Customization point for actor allocation.
 * @ingroup Actor
 * @tparam _Actor The actor type to allocate.
 * @tparam _Args  The forwarded constructor argument types.
 * @param  args   The constructor arguments for `_Actor`.
 * @return Pointer to a newly constructed `_Actor`, owned by the caller.
 *
 * @details
 * The default implementation simply calls `new _Actor(args...)`. Users may provide their own specialization for an actor
 * type -- not an overload: the engine names `qb::allocate_actor` -- to plug in a memory pool, an arena or a
 * `std::pmr::polymorphic_allocator` for hot-path actor factories. `_Args` are as the engine passes them: `T &` from
 * `Main::addActor()`, which stores its arguments, `T` or `T &` from `addRefActor()`, which forwards its caller's.
 *
 * The returned pointer **must be destructible via `delete` using the matching deallocator**
 * for whatever allocation strategy the override uses, because `std::unique_ptr<Actor>`
 * with the default deleter is used downstream. If a custom allocator requires a specific
 * deleter, wrap it via an intrusive `operator delete` override or request framework-level
 * customization beyond this hook.
 *
 * @code
 * // Example: the objects of `main.addActor<MyHotActor>(core, MyHotActor::Args{...})` come from a pool.
 * template <>
 * MyHotActor* qb::allocate_actor<MyHotActor, MyHotActor::Args &>(MyHotActor::Args &args) {
 *     return my_pool<MyHotActor>::acquire(std::move(args));
 * }
 * @endcode
 */
template <typename _Actor, typename... _Args>
[[nodiscard]] inline _Actor *
allocate_actor(_Args &&...args) {
    return new _Actor(std::forward<_Args>(args)...);
}

/**
 * @class TActorFactory
 * @brief Templated actor factory implementation.
 * @ingroup Actor
 * @tparam _Actor The concrete Actor type this factory will create.
 * @tparam _Args The argument types for the _Actor's constructor.
 * @details This class is used internally to create actor instances with their
 *          constructor arguments, managing type information via ActorProxy.
 */
template <typename _Actor, typename... _Args>
class TActorFactory
    : public IActorFactory
    , public ActorProxy {
    using Tuple = std::tuple<typename actor_factory_param<_Args>::type...>;

    Tuple _parameters;

public:
    explicit TActorFactory(ActorId const id, _Args &&...args)
        : IActorFactory(id)
        , _parameters(actor_factory_forward<_Args>(std::forward<_Args>(args))...) {}

    Actor *
    create() final {
        return create_impl(std::index_sequence_for<_Args...>{});
    }

    [[nodiscard]] bool
    isService() const final {
        // C++20: use concept instead of std::is_base_of_v
        return service_type<_Actor>;
    }

private:
    template <std::size_t... Is>
    Actor *
    create_impl(std::index_sequence<Is...>) {
        // Routes through the `qb::allocate_actor` customization point so users
        // can plug in pool / arena / PMR strategies without forking the framework.
        auto *actor = qb::allocate_actor<_Actor>(std::get<Is>(_parameters)...);
        ActorProxy::setTypeInfo<_Actor>(*actor);
        return actor;
    }
};

/**
 * @typedef actor
 * @brief Alias for the Actor class
 * @details Provided for naming consistency with other lowercase aliases in the framework
 * @ingroup Actor
 */
using actor = Actor;

/**
 * @typedef service_actor
 * @brief Alias for the ServiceActor template class
 * @details Provided for naming consistency with other lowercase aliases in the framework
 * @tparam Tag A unique, **complete** struct Tag identifying the service type (see `ServiceActor`)
 * @ingroup Actor
 */
template <typename Tag>
using service_actor = ServiceActor<Tag>;

/**
 * @typedef coro_context
 * @brief Alias for the CoroContext class
 * @details Provided for naming consistency with other lowercase aliases in the framework
 * @ingroup Actor
 */
using coro_context = CoroContext;

/**
 * @typedef scoped_coro_context
 * @brief Alias for the ScopedCoroContext class
 * @details Provided for naming consistency with other lowercase aliases in the framework
 * @ingroup Actor
 */
using scoped_coro_context = ScopedCoroContext;

/**
 * @typedef ask_event
 * @brief Alias for the AskEvent class
 * @details Provided for naming consistency with other lowercase aliases in the framework
 * @ingroup Actor
 */
using ask_event = AskEvent;

#ifdef QB_WITH_LOGGING
qb::io::log::stream &operator<<(qb::io::log::stream &os, qb::Actor const &actor);
#endif

/**
 * @brief Stream output operator for Actor objects
 * @details Formats and outputs actor information to a stream
 *
 * @param os Output stream to write to
 * @param actor The Actor object to format and output
 * @return Reference to the output stream
 * @ingroup Actor
 */
std::ostream &operator<<(std::ostream &os, qb::Actor const &actor);

namespace detail {
/**
 * @brief The `Tag` a service actor type registers under, deduced from its `ServiceActor<Tag>` base (Huly QB-1007).
 * @details Declared only: it is named in `decltype`, never called. The engine reads a service's id through
 *          `Actor::registerIndex<service_tag_t<T>>()`, never through `ServiceActor<Tag>::ServiceIndex`, which is 0
 *          until its dynamic initialiser has run -- an initialiser unordered against every other static.
 */
template <typename Tag>
std::type_identity<Tag> service_tag_of(ServiceActor<Tag> const *) noexcept;
template <typename _ServiceActor>
using service_tag_t = typename decltype(detail::service_tag_of(static_cast<_ServiceActor const *>(nullptr)))::type;

/**
 * @brief Counts a `VirtualCore` alive in the service registry for exactly as long as the core exists (Huly QB-1007).
 * @details `VirtualCore`'s empty base: it is built before the core seeds its id pool from the registered-tag count
 *          and destroyed after the pool. While any core is counted, that count cannot move -- a service tag that
 *          registered then would take an id the pool hands to ordinary actors, so `Actor::registerIndex<Tag>()`
 *          refuses it. Defined in VirtualCore.cpp, under the registry mutex.
 */
struct service_registry_seal {
    service_registry_seal() noexcept;
    ~service_registry_seal() noexcept;
    service_registry_seal(service_registry_seal const &)            = delete;
    service_registry_seal &operator=(service_registry_seal const &) = delete;
};

/// `qb::mono_now()` in nanoseconds as the calling core samples it: read at most once per pass, on the pass's first call,
/// and the same value for the rest of it -- `VirtualCore::time()`'s monotonic twin, what `qb::deadline` is measured on
/// (Huly QB-1199). Never a breaker's or a limiter's clock: one also fed by hand would see it go back within a pass.
[[nodiscard]] std::uint64_t pass_mono_nanos() noexcept;
} // namespace detail

} // namespace qb

#endif // QB_ACTOR_H
