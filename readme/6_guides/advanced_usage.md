# Advanced usage

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported)

Five techniques for non-trivial systems: defining a custom wire protocol, scaling actors across cores, running coroutines safely inside actors, structuring shared logic as service actors, and composing the qbm modules with your own actors.

**Prerequisites:** [Writing actors with `qb::Actor`](../4_qb_core/actor.md), [The engine: `qb::Main` and `VirtualCore`](../4_qb_core/engine.md), [Building network actors](../5_core_io_integration/network_actors.md) — **See also:** [Actor patterns](../4_qb_core/patterns.md), [C++20 coroutines](../3_qb_io/coroutines.md), [Framing messages with protocols](../3_qb_io/protocols.md), [Performance tuning](./performance_tuning.md)

## Summary

Each technique below builds on a primitive that another page owns. This guide does not re-teach those primitives; it shows how to combine them in production-shaped designs and points to the page that defines each one. Every code sample is grounded in a header under `qb/src` or an example under `examples/`, cited with a `<!-- src: -->` comment. Where the framework has a sharp edge — a `noexcept` boundary that calls `std::terminate`, a pointer that dangles after `kill()`, a coroutine that must not touch actor state — the pitfall is called out inline rather than left for you to discover at runtime.

The five sections are independent. Read the one you need.

## Custom wire protocols

When an actor speaks a binary or text format that none of the built-in protocols frame, you implement the framing yourself. A protocol is a class deriving from `qb::io::async::AProtocol<IO_>` that decides where one message ends and hands each complete message to its I/O component. The base contract — `getMessageSize()`, `onMessage(std::size_t)`, `reset()`, and the `_io` reference — is owned by [Framing messages with protocols](../3_qb_io/protocols.md); this section shows the end-to-end shape of a custom binary protocol with a header, including the serialization half that the protocols page does not cover.

### The two halves: framing and serialization

A custom protocol has two independent pieces:

- **Framing (inbound).** A subclass of `AProtocol<IO_>` that scans the input buffer (`this->_io.in()`), returns the size of the next complete message from `getMessageSize()` (or `0` when more bytes are needed), and on a complete message reconstructs the application type and dispatches it via `this->_io.on(parsed_message)`.
- **Serialization (outbound).** A specialization of `qb::allocator::pipe<char>::put<T>` that writes your application type `T` into the output buffer in the same wire format. This is what makes `*this << my_message;` produce the right bytes.

The example below frames an 8-byte header (magic, version, type, payload length) followed by a variable-length payload.

```cpp
// <!-- src: examples/05-services/01-tcp-chat/shared/Protocol.h -->
#include <qb/io/async.h>
#include <qb/system/allocator/pipe.h>
#include <cstdint>
#include <cstring>
#include <string>

namespace chat {

struct MessageHeader {        // 8 bytes on the wire
    uint16_t magic;           // 'QC' (0x5143)
    uint8_t  version;         // protocol version
    uint8_t  type;            // MessageType
    uint32_t length;          // payload size in bytes
};

constexpr uint16_t PROTOCOL_MAGIC   = 0x5143;
constexpr uint8_t  PROTOCOL_VERSION = 0x01;

enum class MessageType : uint8_t { AUTH_REQUEST = 1, CHAT_MESSAGE, USER_LIST };

struct Message {              // the application-level type
    MessageType type{};
    std::string payload;
};

// Inbound framing: subclass AProtocol<IO_>.
template <typename IO_>
class ChatProtocol : public qb::io::async::AProtocol<IO_> {
    static constexpr std::size_t HEADER_SIZE      = sizeof(MessageHeader);
    static constexpr std::size_t MAX_PAYLOAD_SIZE = 64 * 1024;

public:
    using message = Message;  // type alias the I/O component reads back

    explicit ChatProtocol(IO_ &io) noexcept
        : qb::io::async::AProtocol<IO_>(io) {}

    // Return the size of the next complete message, or 0 if more data is needed.
    std::size_t getMessageSize() noexcept override {
        auto &buffer = this->_io.in();
        if (buffer.size() < HEADER_SIZE)
            return qb::io::async::IProtocol::kNoMessage;

        MessageHeader header{};
        std::memcpy(&header, buffer.cbegin(), HEADER_SIZE);
        if (header.magic != PROTOCOL_MAGIC || header.version != PROTOCOL_VERSION) {
            this->not_ok();
            return qb::io::async::IProtocol::kNoMessage;
        }

        const auto max_message_size = this->_io.max_message_size();
        if (header.length > MAX_PAYLOAD_SIZE || max_message_size < HEADER_SIZE ||
            header.length > max_message_size - HEADER_SIZE) {
            this->not_ok();
            return qb::io::async::IProtocol::kNoMessage;
        }

        const auto total_size = HEADER_SIZE + static_cast<std::size_t>(header.length);
        return buffer.size() < total_size ? qb::io::async::IProtocol::kNoMessage : total_size;
    }

    // Called once a full message is buffered; reconstruct and dispatch it.
    void onMessage(std::size_t size) override { // not noexcept: a throw ends the session (handler_error)
        auto &buffer = this->_io.in();
        MessageHeader header{};
        std::memcpy(&header, buffer.cbegin(), HEADER_SIZE);
        Message msg{static_cast<MessageType>(header.type),
                    std::string(buffer.cbegin() + HEADER_SIZE, buffer.cbegin() + size)};
        this->_io.on(msg);                      // hand the message to the I/O component
    }

    void reset() noexcept override {}           // no cached partial state
};

} // namespace chat
```

This bounds the length before allocation and waits for the complete frame. Constructing the payload string and dispatching can still throw -- memory exhaustion, a throwing handler -- and `onMessage()` is not `noexcept`, so the read loop contains it: logged with its `what()`, the session ended with `disconnect_reason::handler_error` (Huly QB-1283). Declared `noexcept`, it would terminate the process.

The outbound half is a single specialization in a `.cpp`:

```cpp
// <!-- src: examples/05-services/01-tcp-chat/shared/Protocol.cpp -->
namespace qb::allocator {

template <>
pipe<char> &pipe<char>::put<chat::Message>(const chat::Message &msg) {
    chat::MessageHeader header{
        chat::PROTOCOL_MAGIC,
        chat::PROTOCOL_VERSION,
        static_cast<uint8_t>(msg.type),
        static_cast<uint32_t>(msg.payload.size())};

    this->put(reinterpret_cast<const char *>(&header), sizeof(header));
    if (!msg.payload.empty())
        this->put(msg.payload.data(), msg.payload.size());
    return *this;
}

} // namespace qb::allocator
```

### Attaching the protocol to a session

A network actor (or a session it owns) selects its protocol with `switch_protocol<Protocol>(*this)`, declared in `qb/io/async/io.h`. The session declares the protocol type and activates it once, typically in its constructor or `on(event::connected)`:

```cpp
// <!-- src: examples/05-services/01-tcp-chat/server/ChatSession.h -->
class ChatSession : public qb::io::use<ChatSession>::tcp::client<ServerActor> {
public:
    using Protocol = chat::ChatProtocol<ChatSession>;

    explicit ChatSession(ServerActor &server)
        : qb::io::use<ChatSession>::tcp::client<ServerActor>(server) {
        this->template switch_protocol<Protocol>(*this);   // activate the framer
    }

    // Parsed messages arrive here, in the actor's single-threaded context.
    void on(const chat::Message &msg) { /* dispatch by msg.type */ }
};
```

Once attached, the parsed `chat::Message` arrives at `on(const chat::Message&)`, and sending is `*this << chat::Message{...}`. The `use<>` mixin that turns the class into a TCP endpoint is owned by [Building network actors](../5_core_io_integration/network_actors.md).

**Pitfalls.**

- `getMessageSize()` must leave valid fragmented input untouched and return the full frame size only when all bytes are buffered. Validate the header and both the application and I/O size ceilings before payload construction. On an invalid header or length, call `not_ok()`; do not try to resynchronize by returning `0` over the same bytes.
- `onMessage()` may call `switch_protocol()` or `clear_protocols()` (for example, an HTTP-to-WebSocket upgrade). The I/O component snapshots the old protocol's `should_flush()` policy *before* invoking `onMessage()` and flushes the message's bytes by it, whatever the call installed. A protocol cleared during the call is destroyed once the read pass has returned, never under its own `onMessage()` (since 3.4, Huly QB-1278). If you switch protocols inside `onMessage()`, do not touch `this->_io.in()` afterward through the old protocol's state.
- On an unrecoverable framing error, signal `this->not_ok()` (inherited from `AProtocol`) so the I/O component closes the connection; returning `0` forever silently stalls the stream instead.

## Scaling actors across cores

`qb::Main` launches one `VirtualCore` worker thread per configured core, and an actor is pinned to the core it was created on for its whole life — it never migrates. You place actors on cores explicitly; the engine moves messages between cores over lock-free queues. The engine API is owned by [The engine: `qb::Main` and `VirtualCore`](../4_qb_core/engine.md); this section covers the placement and distribution patterns.

### Placement

Place an actor on a specific core with `Main::addActor<T>(core_id, args...)`, or configure a core through `Main::core(core_id)` and use its `addActor`/`builder()` API. All placement happens *before* `start()`.

```cpp
// <!-- src: examples/01-actors/04-cores-and-placement.cpp -->
#include <qb/actor.h>
#include <qb/main.h>
#include <thread>

int main() {
    qb::Main engine;

    const unsigned int n_cores = std::thread::hardware_concurrency();
    const unsigned int cores_to_use = std::max(2u, std::min(4u, n_cores));

    // A WorkerActor on each used core, collected into a vector...
    std::vector<qb::ActorId> workers;
    for (unsigned int i = 0; i < cores_to_use; ++i)
        workers.push_back(engine.addActor<WorkerActor>(i % cores_to_use));

    // ...then one DispatcherActor on core 0 that owns the worker ids.
    engine.addActor<DispatcherActor>(0, workers);

    engine.start();   // spawns one worker thread per used core
    engine.join();
    return engine.hasError() ? 1 : 0;
}
```

To add several actors to one core fluently, use the builder:

```cpp
// <!-- src: qb/src/qb/core/Main.h (CoreInitializer::builder) -->
engine.core(0)
    .builder()
    .addActor<Logger>()
    .addActor<MetricsCollector>()
    .addActor<HealthMonitor>();
```

### Pinning and idle latency

Two per-core knobs affect placement performance, both set on the `CoreInitializer` returned by `Main::core(core_id)` before `start()`:

- `setAffinity(CoreIdSet)` pins the worker thread to one or more physical CPU cores so the OS scheduler does not migrate it. `qb::NoAffinity` opts out. Without it, core `i` is pinned to the `i`-th CPU of the mask its thread inherits (since 3.3).
- `setLatency(qb::duration)` sets how long an idle core waits before re-checking its mailbox. `qb::duration::zero()` (the default) is the busy, lowest-latency mode; a non-zero value trades latency for lower CPU usage when the core is idle. `Main::setLatency(...)` overwrites the latency of every core registered so far (by `core(i)` or `addActor`) and touches no other: call it after the last actor is added, then set the cores that differ.

```cpp
// <!-- src: qb/src/qb/core/Main.h (CoreInitializer::setAffinity / setLatency) -->
using namespace std::chrono_literals;

engine.core(0).setLatency(qb::duration::zero());   // hot path: no idle wait
engine.core(1).setLatency(100us);                  // background work: yield when idle
engine.core(1).setAffinity(qb::CoreIdSet{2});      // pin core-1 worker to CPU 2
```

`setLatency` takes a `qb::duration` (a `std::chrono::nanoseconds` span). Pass an integer duration with a whole number of nanoseconds per tick. See [the time vocabulary](../0_foundations/time.md) for the canonical span and instant types.

### Distribution patterns

- **Round-robin dispatch.** A dispatcher actor on one core holds the `ActorId`s of workers on other cores and sends each task to the next worker in rotation — a rotating index plus `push<Event>(workers[index], args...)`. This is the pattern in `04-cores-and-placement.cpp`, whose `DispatcherActor::dispatchOne()` round-robins one event across the worker vector and then paces the next one with a coroutine timer — `spawn(...)` + `co_await ctx.sleep(10ms)` + `ctx.push<DispatchTickEvent>()` — so the core keeps serving the worker that shares it while the dispatcher waits. <!-- src: examples/01-actors/04-cores-and-placement.cpp:278-315 -->
- **Forwarding.** `forward(dest, event)` preserves the source and copies the event bytes into a pipe or mailbox. Take the event by non-const reference. Do not use it again after forwarding.
- **Broadcast.** `broadcast<Event>(args...)` sends an event to every actor on every core; `push<Event>(qb::BroadcastId(core_id), args...)` targets every actor on a single core. Broadcast events cannot be `reply()`-ed to or `forward()`-ed.
- **Runtime discovery.** Instead of hard-coding worker `ActorId`s, an actor can `co_await qb::require<Worker>(ctx, timeout)` to get the live workers' ids directly (works inside `onInit` — discover before activating), or `co_await qb::ping(ctx, target, timeout)` to probe one. The legacy fire-and-forget `require<WorkerA, WorkerB>()` + `on(RequireEvent&)` + `is<WorkerA>(event)` still works. This decouples placement from wiring and is detailed in [Actor patterns](../4_qb_core/patterns.md).

**Pitfalls.**

- Actors must be constructed from inside a `VirtualCore` worker thread, not from the main thread or an arbitrary user thread. Use `Main::addActor<T>(...)` (before `start()`) or `addRefActor<T>()` (from within a handler); both satisfy this. Constructing an actor directly is a debug-assert failure.
- `push`, `send`, and `broadcast` are `noexcept`. If growing the pipe buffer or running an event constructor throws across that boundary, the process calls `std::terminate()`. Keep event constructors small and allocation-light. This is intentional, not a bug to work around.
- `kill()` clears `_alive`. The current handler finishes. The core discards queued events for the actor without running its handlers and calls `~Actor()` later.

## Coroutine patterns inside actors

`Actor::spawn()` and `Actor::spawn_detached()` are the two supported ways to run a C++20 coroutine inside an actor. Both launch the coroutine in an *isolated context* on the actor's own `VirtualCore` and return immediately; the actor keeps processing other events while the coroutine is suspended at a `co_await`. They differ only in lifetime:

- **`spawn()` — recommended default.** *Scoped* to the actor: `kill()` cancels it at the next cancellation-aware suspension point. Its callable receives a `qb::ScopedCoroContext` with cancellation-aware operations (`ctx.sleep`, `ctx.until_cancelled`, `ctx.cancellation_point`, `ctx.cancellable`). Request/response patterns (`qb::ask`, `qb::ask_all`, `qb::run_saga`, …) are free functions in `qb/patterns.h` built on it.
- **`spawn_detached()` — fire-and-forget.** *Detached* from the actor's cancellation scope: killing the actor does not cancel it. Its callable receives a plain `qb::CoroContext`. It can finish after the actor dies only while another actor keeps the same core running; arrange a completion event before the last actor stops. <!-- src: qb/src/qb/core/VirtualCore.h:1780-1791; qb/src/qb/core/VirtualCore.cpp:1167-1169 -->

The coroutine layer itself — `task<T>`, awaiters, `sleep`, channels, scopes — is owned by [C++20 coroutines](../3_qb_io/coroutines.md). This section covers the actor-safety contract, which both entry points share.

### The isolation rule

A spawned coroutine **must not touch actor member variables after any `co_await`.** The actor may be destroyed while the coroutine is suspended; dereferencing it then is undefined behavior. The rule in practice:

1. Capture everything you need **by value** before the first `co_await`. Never capture `this` or capture by reference.
2. After suspension, communicate back to the actor **only** through the `CoroContext` (`ctx`) the coroutine receives: `ctx.push<Event>(...)` (to self), `ctx.push_to<Event>(dest, ...)`, `ctx.id()`, and `ctx.time()`. Events sent to a dead actor are dropped, so this is always safe.

```cpp
// <!-- src: examples/03-coroutines/02-actor-coroutines.cpp -->
#include <qb/actor.h>
#include <qb/io/async/coroutine.h>

void on(StartProcessing &req) {
    // Snapshot everything BEFORE the coroutine — capture by value only.
    int         req_id = req.request_id;
    std::string data   = req.data;
    qb::mono_time start = qb::mono_now(); // elapsed time is monotonic: time() is a date
    qb::ActorId sender = req.getSource();

    spawn([req_id, data, start, sender](auto ctx)
                    -> qb::io::async::task<void> {
        // Isolated context: NO access to actor members here.
        std::string result = co_await AsyncService::process_data(data);
        auto elapsed = static_cast<uint64_t>((qb::mono_now() - start).count()); // nanoseconds

        // Only way back into the actor: an event via ctx.
        ctx.template push<ProcessingComplete>(req_id, result, elapsed);
    });
    // Returns immediately; the result lands later in on(ProcessingComplete&).
}
```

The result arrives as an ordinary event handler — `on(ProcessingComplete&)` — running back in the safe, single-threaded actor context with exclusive access to the actor's state.

### Lifecycle

- `spawn()` and `spawn_detached()` must be called from the actor's `VirtualCore` worker thread; each debug-asserts that the calling thread runs the actor's `VirtualCore`.
- Each call creates two coroutine frames by design (a lifetime-tracking wrapper plus your body). The wrapper increments a reference-counted census cell that outlives the actor (a plain count — the frame and the actor share one thread), so a suspended coroutine cannot use-after-free its owner.
- A `spawn()` coroutine also joins the actor's cancellation scope; `kill()` cancels the scope, so any of its coroutines parked on a cancellation-aware op (`ctx.sleep`, `qb::ask`, `ctx.until_cancelled`, `ctx.cancellation_point`) unwind promptly instead of running to a long timeout. `spawn_detached()` is not cancelled by that scope; completion still requires its VirtualCore to remain running.
- `has_active_coroutines()` reports whether any spawned coroutine is still in flight — useful when deciding whether it is safe to `kill()`.

**Pitfalls.**

- Capturing `this` or any reference into the spawned lambda is a dangling-pointer / data-race bug that sanitizers may not catch, because the corruption happens only when the actor dies mid-suspension. Capture by value.
- Never call a blocking `run_sync()` on a coroutine from inside an actor handler — it blocks the entire `VirtualCore` thread, stalling every actor on that core. Drive coroutines through `spawn` (or `spawn_detached`) only.

## Service actors for shared logic

A `qb::ServiceActor<Tag>` is a singleton-style actor: exactly one instance per `VirtualCore` per `Tag`. Other actors on the same core reach it directly with `getService<T>()`, which returns a raw pointer (or `nullptr` if no such service exists on that core) — a same-core tag lookup with no event round-trip. This is the idiomatic home for per-core shared infrastructure: a connection pool, a config cache, a metrics sink, a logger.

```cpp
// <!-- src: qb/tests/core/system/actor/actor-add.cpp -->
#include <qb/actor.h>

struct ConfigTag {};   // unique tag identifies the service type

class ConfigService : public qb::ServiceActor<ConfigTag> {
    qb::unordered_map<std::string, std::string> _settings;
public:
    qb::io::async::task<bool> onInit() override { co_return true; }
    std::string get(const std::string &key) const {
        auto it = _settings.find(key);
        return it != _settings.end() ? it->second : std::string{};
    }
};

class WorkerActor : public qb::Actor {
public:
    qb::io::async::task<bool> onInit() override {
        // Direct, same-core access — no event needed.
        if (auto *cfg = getService<ConfigService>())
            _timeout = cfg->get("timeout");
        co_return true;
    }
private:
    std::string _timeout;
};
```

Register the service on each core before the workers that depend on it (placement order within a core is creation order):

```cpp
// <!-- src: qb/src/qb/core/Main.h (CoreInitializer::builder) -->
engine.core(0)
    .builder()
    .addActor<ConfigService>()   // service first
    .addActor<WorkerActor>()     // then dependents that call getService<ConfigService>()
    .addActor<WorkerActor>();
```

**Properties and pitfalls.**

- One instance **per core**: `getService<T>()` only resolves a service that exists on the *calling* actor's core. For cross-core access, send an event to the service's `ActorId` instead of holding a pointer. The returned pointer must never be cached and dereferenced from another core's thread.
- The tag's `ServiceId` index is allocated once per process and stays stable, but `Actor::id()` names a nonzero-generation service instance. `getServiceId<Tag>(core)` returns its separate generation-zero logical address. Logical messages bind to the current instance once on receipt; a stored instance ID or handle cannot resolve a replacement within that engine run. First registration while a core lives remains refused (invalid address, CRIT, debug assert), so load images introducing tags before `Main::start`. Ordinary capacity is independent of registered tags. Source: `src/qb/core/ActorId.h` (`service_address`, `service_instance`), `src/qb/core/VirtualCore.cpp` (`__register_service__`, `__receive_events__`); see [Writing actors](../4_qb_core/actor.md#services-one-per-core-per-tag).
- The service is still an actor: it has a mailbox and can `registerEvent`/`on(...)` like any other actor. `getService<T>()` is a fast path for same-core callers, not a replacement for the event system across cores.
- Capture `service->id()` for a specific incarnation, or keep `getServiceId<Tag>(core)` when requests intentionally follow the current service. `getService<T>()` is phase-blind: non-null can mean Activating or killed but not yet reaped; cache/dereference a raw pointer only while its instance still exists on this core. A service handle's `ready_async()` snapshots its instance when called and will not switch targets if the handle is reassigned before the task is awaited. Source: `src/qb/core/VirtualCore.h` (`VirtualCore::getService`), `src/qb/core/Actor.h` (`ActorHandle::ready_async`).

## Composing qbm modules

The qbm modules — qbm-http (HTTP/1.1 always; HTTP/2, WebSocket, and JWT on SSL-enabled builds; optional HTTP/3 when QUIC and nghttp3 are present), qbm-pgsql (PostgreSQL), and qbm-redis (Redis) — are application protocols built on the same `qb-io` foundation your actors use. WebSocket is a capability of qbm-http (`qb::http::ws`, under `<qbm/http/ws.h>`), not a separate module. Composing a module means treating its client as ordinary asynchronous work owned by an actor: the actor issues a request, the result returns as a callback or coroutine resumption on the actor's own `VirtualCore`, and the actor forwards it onward as an event. Because the module client lives on the actor's core, it inherits the same single-threaded, no-locks discipline as everything else on that core.

### Build-time composition

Modules are separate repositories added as git submodules under `qbm/` and discovered by CMake. The repo root calls `qb_load_modules("${CMAKE_CURRENT_SOURCE_DIR}/qbm")`, which `add_subdirectory()`s every subdirectory that contains a `CMakeLists.txt` and exposes a `qbm::<name>` alias target for each registered module (`http`, `pgsql`, `redis`). Link the module you need:

```cmake
# <!-- src: qbm/http/README.md (target_link_libraries ... qbm::http); qb-dev/CMakeLists.txt (qb_load_modules) -->
target_link_libraries(my_app
    PRIVATE
        qb::core      # actor engine
        qb::io        # async runtime
        qbm::http     # HTTP/1.1; HTTP/2, WebSocket, HTTP/3 on SSL/QUIC builds
        qbm::redis    # Redis client module
)
```

To start a module of your own, `script/qb-new-module.sh` scaffolds one from the `qb-sample-module` template:

```bash
# <!-- src: qb/script/qb-new-module.sh:66, qb/script/qb-new-module.sh:126-136, qb/script/qb-new-module.sh:209-212, qb/script/qb-new-module.sh:216-233 -->
curl -fsSL https://raw.githubusercontent.com/isndev/qb/main/script/qb-new-module.sh | bash /dev/stdin mymodule
```

Run it from your project's `qbm/` directory and the result is picked up by the `qb_load_modules` call above as `qbm::mymodule`. It creates nothing outside `mymodule/`, refuses to overwrite it (even one that appears while the template is being fetched), aborts on the first failed step, and removes what it made if it does not finish. Like `qb-new-project.sh` it is **bash**, so on Windows it needs WSL or Git Bash; nothing else in the module build path does.

> **Which revision of the template you get is derived, not assumed.** The script resolves the template ref from the qb version it ships with: an explicit `QB_TEMPLATE_REF` wins, then a tag matching that qb release, then — only when the release is known not to exist yet — the development line, and finally the template's default branch, which it reports as a fallback rather than taking silently. A rung is passed over only when the remote answered that the ref is absent; a probe that fails stops the run instead. So a scaffolded module is paired with the qb it was written for by construction, and the pairing cannot drift the way it did before 3.0, when the template carried its own qb pointer and went two major versions stale without anything noticing.
>
> The template's `master` still carries the pre-3.0 shape and does not configure against a current qb — it has no `SOURCES`, its `test/CMakeLists.txt` calls a `qb_register_module_gtest()` that does not exist (the current spelling is `qb_register_module_test()`), and its actors override `onInit()` as `bool` rather than `qb::io::async::task<bool>`. Nothing routes you there, and since 2026-08-11 that is doubly true: `master` is no longer the template's default branch (`main` is, and it carries `v3.0.0`), and the resolution above matches `v3.0.0` on its first rung, so it never reaches a development line or a default branch at all. `master` is named here only so a `git clone` of the template by hand — which now lands on `main`, not `master` — is not mistaken for what the script produces, and so that anyone who checks out the old branch deliberately knows what they have.
>
> Whatever you scaffold, a qbm module **cannot be configured standalone** — `qb_register_module()` and `qb_add_test()` are development-time helpers an installed qb does not ship. The generated tree carries a `.github/ci/superbuild/CMakeLists.txt` for exactly that reason: it is the only root from which one module builds on its own, and it is the same file, byte for byte, that `qbm-http`, `qbm-pgsql` and `qbm-redis` each ship. Those three remain the reference for the 3.0 layout.

Each qbm module is a compiled library (`qb_register_module` with a `SOURCES` list), not header-only. Linking `qbm::<mod>` is `PUBLIC`-transitive: it pulls in `qb::core` and `qb::io`, and `qb_register_module` propagates the selected qb standard to the consumer through `target_compile_features(... PUBLIC cxx_std_${QB_CXX_STANDARD})`, so your target compiles at the framework-required language level automatically.

### Runtime composition pattern

A service-facing actor typically:

1. Owns a module client (HTTP, Redis, PostgreSQL) constructed on its `VirtualCore`.
2. On an inbound request event, captures the request data by value and issues the module call.
3. Returns the module's result to the requester as an event — keeping the boundary between "this actor talks to Redis" and "that actor handles business logic" clean.

The example applications under `examples/06-modules/` (HTTP servers with routing and middleware, the WebSocket chat, Redis pub/sub and streams, PostgreSQL transactions) demonstrate full wiring. Two composition styles recur:

- **Callback style.** The module client takes a completion callback that fires on the actor's core when the operation finishes; inside it the actor pushes a result event. Suitable for fire-and-forget and simple request/response.
- **Coroutine style.** The actor `spawn`s a coroutine that `co_await`s the module operation, then returns the result through `ctx.push<Event>(...)`. This reads as straight-line code and composes naturally with the isolation rule above — capture the request by value, await, push back. Suitable for multi-step flows (read from Redis, then query PostgreSQL, then reply). Use `spawn`, not `spawn_detached`: a module awaiter registers no `on_cancel` hook, so a detached coroutine parked in one is bounded by nothing at all — wrap it with `ctx.cancellable(...)` or a deadline if you need it interruptible.

**Pitfalls.**

- A module client is thread-affine like every `qb-io` object: it must not be shared across cores. Create one per actor (or per core), not one global client.
- The coroutine-style composition is still bound by the [isolation rule](#coroutine-patterns-inside-actors): do not touch the actor's members after the first `co_await` on a module operation. Capture the request, await, and reply through `ctx`.

## See also

- [Framing messages with protocols](../3_qb_io/protocols.md) — the `AProtocol` contract and the built-in framers.
- [The engine: `qb::Main` and `VirtualCore`](../4_qb_core/engine.md) — placement, affinity, latency, and shutdown in depth.
- [C++20 coroutines](../3_qb_io/coroutines.md) — `task<T>`, awaiters, channels, scopes, and combinators.
- [Actor patterns](../4_qb_core/patterns.md) — service registries, supervision, request/response, and `require<>` discovery.
- [Building network actors](../5_core_io_integration/network_actors.md) — the `qb::io::use<>` mixins that attach transports and protocols to actors.
- [Performance tuning](./performance_tuning.md) and [Resource management](./resource_management.md) — when to apply these techniques and how to measure their effect.
