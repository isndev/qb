# TCP chat: an annotated walkthrough

> **Audience:** Adopter · **Status:** stable · **Verified-against:** qb 3.3.0 (C++20 default, C++23 supported)

A line-by-line reading of the `05-services/01-tcp-chat` example: how a multi-actor TCP server accepts connections, frames a custom binary protocol, manages per-client sessions, and centralizes chat state, paired with a reconnecting client.

**Prerequisites:** [Network-enabled actors](../network_actors.md), [Async I/O inside actors](../async_in_actors.md) — **See also:** [Message broker analysis](./message_broker_analysis.md), [Custom protocols](../../3_qb_io/protocols.md)

## Summary

The example lives at `examples/05-services/01-tcp-chat/` and builds two executables, a server and a client, that share one protocol definition. It is a working reference for five concerns that recur in every networked qb application:

- accepting TCP connections and handing them off across cores (`qb::io::use<T>::tcp::acceptor`);
- managing a pool of per-client sessions inside one actor (`qb::io::use<T>::tcp::io_handler<Session>`);
- framing a custom binary message format (`qb::io::async::AProtocol<IO_>` plus a `qb::allocator::pipe<char>::put<T>` specialization);
- centralizing shared application state in a single-owner actor (`ChatRoomActor`);
- a client that connects asynchronously and reconnects on failure (`qb::io::async::tcp::connect`, plus `spawn(...)` + `co_await ctx.sleep(d)` for the retry delay).

The directory layout:

```text
examples/05-services/01-tcp-chat/
├── shared/        Protocol.h, Protocol.cpp, Events.h  (linked into both binaries)
├── server/        AcceptActor, ServerActor, ChatSession, ChatRoomActor, main.cpp
└── client/        ClientActor, InputActor, main.cpp
```

<!-- src: examples/05-services/01-tcp-chat/CMakeLists.txt -->

> **A note on the source.** `io_handler::registerSession()` returns a nullable pointer (`ChatSession*`) — the DoS-hardening contract that returns `nullptr` when a session cap or ID collision closes the incoming socket. The checked-in example already uses this form, binding `auto* session` and null-checking before use. This page documents that contract.

## Architecture

The server splits four responsibilities across cores. Connection acceptance, session I/O, and chat logic each run on their own `VirtualCore`, so a burst of accepts never stalls message broadcasting and vice versa.

```mermaid
flowchart TD
    CL["TCP clients<br/>connect to :3001 / :3002"] --> AA["AcceptActor ×2 — core 0<br/>listen + round-robin"]
    AA -- "NewSessionEvent (carries the accepted socket)" --> SA["ServerActor ×2 — core 1<br/>owns a map of ChatSession ×N<br/>protocol parse + per-client timeout"]
    SA -- "AuthEvent / ChatEvent / DisconnectEvent" --> CR["ChatRoomActor — core 3<br/>usernames · presence · broadcast"]
    CR -- "SendMessageEvent (routed to the owning ServerActor)" --> SA
    SA -- "write via ChatSession" --> CL
```

The actual core placement is set in `server/main.cpp`: `ChatRoomActor` on core 3, two `ServerActor`s on core 1, and two `AcceptActor`s on core 0 listening on ports 3001 and 3002. There is no actor on core 2; the numbering leaves headroom.

<!-- src: examples/05-services/01-tcp-chat/server/main.cpp -->

```cpp
// src: examples/05-services/01-tcp-chat/server/main.cpp
qb::Main engine;

auto chatroom_id = engine.addActor<ChatRoomActor>(3);

auto server_ids = engine.core(1).builder()
                      .addActor<ServerActor>(chatroom_id)
                      .addActor<ServerActor>(chatroom_id)
                      .idList();

engine.core(0).builder()
    .addActor<AcceptActor>(qb::io::uri{"tcp://0.0.0.0:3001"}, server_ids)
    .addActor<AcceptActor>(qb::io::uri{"tcp://0.0.0.0:3002"}, server_ids);

engine.start(true);   // asynchronous start; the calling thread continues
std::cin.get();       // simplified: Enter or EOF ends this wait. The example reads its console through
                      // examples/common/CancelableLineSource.h, and goes on serving after EOF.
engine.stop();
engine.join();
```

`engine.core(1).builder()` is the fluent multi-actor form of `addActor`; `idList()` returns a `qb::ActorIdList` (an alias for `std::vector<qb::ActorId>`) holding the IDs of the two `ServerActor`s, which is then passed to each `AcceptActor` for round-robin dispatch.

## The shared protocol

Both binaries link `shared/Protocol.{h,cpp}`. The wire format is a fixed 8-byte header followed by a UTF-8 payload.

```cpp
// src: examples/05-services/01-tcp-chat/shared/Protocol.h
struct MessageHeader {
    uint16_t magic;    // 'QC' == 0x5143
    uint8_t  version;  // 0x01
    uint8_t  type;     // chat::MessageType
    uint32_t length;   // payload byte count
};

constexpr uint16_t PROTOCOL_MAGIC   = 0x5143;
constexpr uint8_t  PROTOCOL_VERSION = 0x01;

enum class MessageType : uint8_t {
    AUTH_REQUEST = 1,  // client -> server: join with a username
    AUTH_RESPONSE,     // server -> client: authentication result
    CHAT_MESSAGE,      // bidirectional: a chat line
    USER_LIST,         // server -> client: active users (declared, unused here)
    ERROR              // server -> client: error notification
};

struct Message {
    MessageType type;
    std::string payload;
};
```

### Parsing: `ChatProtocol<IO_>`

`ChatProtocol` derives from `qb::io::async::AProtocol<IO_>` and implements the three pure-virtual members the framework calls (`getMessageSize`, `onMessage`, `reset`), plus the `using message = Message;` alias the I/O layer expects. The framer keeps no partial state: each inspection copies the header into a local value.

The framework drives parsing in two phases. After each read it calls `getMessageSize()`; the protocol inspects the input buffer (`this->_io.in()`) and returns either `0` ("need more bytes") or the total size of one complete message. When a non-zero size is returned and that many bytes are buffered, the framework calls `onMessage(size)`, which reconstructs the `Message` and dispatches it to the owning I/O object via `this->_io.on(msg)`.

```cpp
// src: examples/05-services/01-tcp-chat/shared/Protocol.h
static constexpr std::size_t MAX_PAYLOAD_SIZE = 64 * 1024;

std::size_t getMessageSize() noexcept override {
    auto& buffer = this->_io.in();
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
```

`IProtocol::kNoMessage` (`0`) means that no complete frame is available yet. A partial header and a valid header whose body is still fragmented both leave the input bytes untouched. The parser admits a length only when it fits both the 64 KiB application ceiling and the I/O object's `max_message_size()`; subtraction after the `max_message_size < HEADER_SIZE` check avoids unsigned underflow. Invalid headers and oversized frames call `not_ok()`, making the framing error terminal. Once the full frame is present, `onMessage()` rereads the header, constructs the payload directly from the admitted buffer range, and dispatches the `Message`; `reset()` is a no-op because there is no cached parse state.

The ceiling prevents an allocation from the advertised length during `getMessageSize()`. `onMessage()` still constructs a `std::string` and dispatches to the handler; memory exhaustion or a throwing handler throws out of it, and the read loop contains that: logged with its `what()`, the session ended with `disconnect_reason::handler_error` (Huly QB-1283) -- the protocol declares no `noexcept`, which would have terminated the process.

### Serialization: a `pipe<char>::put<chat::Message>` specialization

Sending is symmetric. `shared/Protocol.cpp` specializes `qb::allocator::pipe<char>::put` for `chat::Message`, so any I/O object can write a message with `*this << msg;`. The `operator<<` on a qb-io object forwards to `publish()`, which appends to the output pipe; the specialization decides the bytes.

```cpp
// src: examples/05-services/01-tcp-chat/shared/Protocol.cpp
namespace qb::allocator {
template<>
pipe<char>& pipe<char>::put<chat::Message>(const chat::Message& msg) {
    chat::MessageHeader header{
        chat::PROTOCOL_MAGIC,
        chat::PROTOCOL_VERSION,
        static_cast<uint8_t>(msg.type),
        static_cast<uint32_t>(msg.payload.size())
    };
    this->put(reinterpret_cast<const char*>(&header), sizeof(header));
    if (!msg.payload.empty())
        this->put(msg.payload.data(), msg.payload.size());
    return *this;
}
} // namespace qb::allocator
```

`ChatProtocol` defines no `end` sentinel: the header's length field frames the message, so the framework writes exactly the bytes `put` appended. Code in this example sends with a plain `*this << msg;` — there is no `<< Protocol::end`.

### Events

`shared/Events.h` declares the typed `qb::Event` structs that flow between actors. The notable ones:

- `NewSessionEvent` carries a `qb::io::tcp::socket` by value, transferring ownership of the accepted connection from `AcceptActor` to a `ServerActor`.
- `AuthEvent` / `ChatEvent` carry a `qb::uuid session_id` plus a `qb::string<32>` username or `qb::string<256>` message — fixed-capacity inline strings that avoid a heap allocation per event.
- `SendMessageEvent` carries a `qb::uuid session_id` and a `std::shared_ptr<const chat::Message> message` to deliver to one client. **It is boxed rather than held by value, and that is not a style choice — see the warning below.**
- `DisconnectEvent` carries the `qb::uuid` of the closed session.
- `ChatInputEvent` (client side) carries one line of console input as a `qb::string<256>`.

> **Why `SendMessageEvent` boxes its message.** `chat::Message` is
> `{ MessageType type; std::string payload; }`. Held **by value** inside the event — as this example
> did until the payload was moved to the heap — it puts a bare `std::string` in the event body. The
> engine relocates an event with raw `memcpy` and never runs the source destructor, so a payload
> member may hold no pointer into its own storage; a *short* `std::string` on libstdc++ holds
> exactly that, because `_M_p` addresses its own inline buffer. libc++ recomputes `data()` from
> `this`, which is why the by-value form was invisible on macOS and corrupted on Linux.
> <!-- src: qb/src/qb/core/Actor.h:1093-1104 -->
> It was not hypothetical here: `ChatRoomActor` runs on core 3 and the two `ServerActor`s on core 1
> (`examples/05-services/01-tcp-chat/server/main.cpp:72`, `:78`), and `ChatRoomActor::sendToSession()` does
> `push<SendMessageEvent>(server_id)` (`examples/05-services/01-tcp-chat/server/ChatRoomActor.cpp:161`) — so
> every targeted delivery is a cross-core hop, and short payloads such as `"Welcome Bob"` are the
> common case. Replayed on both standard libraries, the by-value shape reads `self-referential: YES`
> and aborts with `munmap_chunk(): invalid pointer` on libstdc++ while surviving untouched on
> libc++; the `shared_ptr` shape survives on both. The two safe shapes are the ones the sibling
> events use: a `qb::string<N>` for bounded text, or the data on the heap behind a
> `std::shared_ptr` — which is also what [`message_broker`](./message_broker_analysis.md) does, and
> why its own fan-out is sound. `const` matters as much as the pointer: boxing makes the *event*
> relocatable, not the *pointee* owned, so a payload published to another core must not be mutated
> afterwards.
> A debug build would not have let the by-value form pass silently *where it is actually unsafe* —
> before relocating an event cross-core the engine scans it for a pointer into its own storage and
> aborts with a diagnostic; the check is compiled out under `NDEBUG`, and on libc++ there is no
> self-pointer for it to find, which is precisely why a macOS-only workflow never saw it.
> <!-- src: qb/src/qb/core/Actor.h:1105-1108 -->

## Server walkthrough

### `AcceptActor` — listen and dispatch

`AcceptActor` mixes `qb::Actor` with `qb::io::use<AcceptActor>::tcp::acceptor`. The acceptor base owns a `qb::io::tcp::listener` (reached through `transport()`) and raises `on(accepted_socket_type&&)` for each completed connection. `accepted_socket_type` resolves to `qb::io::tcp::socket`.

```cpp
// src: examples/05-services/01-tcp-chat/server/AcceptActor.cpp
qb::io::async::task<bool> AcceptActor::onInit() {
    if (_server_pool.empty()) {
        qb::io::cerr() << "Cannot init AcceptActor with empty server pool" << std::endl;
        co_return false;
    }
    if (transport().listen(_listen_at)) {            // listener::listen returns int; non-zero == failure
        qb::io::cerr() << "Cannot listen on " << _listen_at.source() << std::endl;
        co_return false;
    }
    qb::io::cout() << "AcceptActor listening on " << _listen_at.source() << std::endl;
    start();                                         // arm the accept watcher on this core's event loop
    co_return true;
}
```

Two details correct common misreadings:

- The actor listens on **one** URI, stored as `const qb::io::uri _listen_at`. Two listening ports come from constructing two separate `AcceptActor`s in `main.cpp`, not from one actor binding a list.
- `transport().listen()` is the low-level `qb::io::tcp::listener::listen(uri)`, which returns `int` (`0` on success). The example calls it directly and then `start()` separately. The acceptor mixin also offers a higher-level `bool listen(...)` that auto-arms the watcher; this example does not use it.

Dispatch is round-robin over the server pool, advancing a counter per accept:

```cpp
// src: examples/05-services/01-tcp-chat/server/AcceptActor.cpp
void AcceptActor::on(accepted_socket_type&& new_io) {
    auto server_id = _server_pool[_session_counter++ % _server_pool.size()];
    auto& evt = push<NewSessionEvent>(server_id);
    evt.socket = std::move(new_io);                  // move the socket into the cross-core event
}

void AcceptActor::on(qb::io::async::event::disconnected const&) {
    qb::io::cout() << "AcceptActor disconnected" << std::endl;
    broadcast<qb::KillEvent>();                       // listener died: bring the system down
}
```

Moving the socket into `NewSessionEvent` is what lets the connection travel from core 0 to core 1 safely: the event owns the file descriptor until the `ServerActor` takes it.

### `ServerActor` — a pool of sessions

`ServerActor` mixes `qb::Actor` with `qb::io::use<ServerActor>::tcp::io_handler<ChatSession>`. The `io_handler` base owns a `qb::unordered_map<qb::uuid, std::shared_ptr<ChatSession>>` reached through `sessions()`, and provides `registerSession()` / `unregisterSession()` / `extractSession()`.

> `io_handler` is the session-pool half of the server stack. `qb::io::use<T>::tcp::server<Session>` bundles an acceptor *and* an `io_handler` in one actor; this example keeps them separate (`AcceptActor` + `ServerActor`) so acceptance and session I/O run on different cores.

On a `NewSessionEvent`, the actor adopts the socket into a fresh session, binding the nullable pointer and null-checking it before use:

```cpp
// src: examples/05-services/01-tcp-chat/server/ServerActor.cpp
void ServerActor::on(NewSessionEvent& evt) {
    auto* session = registerSession(std::move(evt.socket));
    if (!session) {                                   // nullptr when the session cap is reached
        qb::io::cout() << "Session rejected (session limit reached)" << std::endl;
        return;
    }
    qb::io::cout() << "New session registered: " << session->id() << std::endl;
}
```

`registerSession()` checks the session cap first, then constructs the `ChatSession`, inserts it into the map keyed by the session's `qb::uuid`, moves the socket into it, calls the session's `start()`, and returns a `ChatSession*`. It returns `nullptr` when a configured session cap is hit (default: unlimited — `QB_DEFAULT_MAX_SESSIONS` is `0`) or on an ID collision, closing the incoming socket in either case; the caller must null-check. <!-- src: qb/src/qb/io/async/io_handler.h:130,976-1052 -->

> **Always null-check.** The return type is `ChatSession*`, not a reference, so the null-checked pointer form above is the pattern to follow — the checked-in example does exactly this, returning early when `registerSession()` hands back `nullptr`. See `qb/src/qb/io/async/io_handler.h`.

`ServerActor` is the bridge between sessions and the room. Sessions call back into it (`server().handleAuth(...)`, `handleChat(...)`, `handleDisconnect(...)`), and it translates those into events for `ChatRoomActor`:

```cpp
// src: examples/05-services/01-tcp-chat/server/ServerActor.cpp
void ServerActor::handleAuth(qb::uuid session_id, const std::string& username) {
    auto& evt = push<AuthEvent>(_chatroom_id);
    evt.session_id = session_id;
    evt.username   = username;
}
```

In the other direction, `ChatRoomActor` sends `SendMessageEvent`s back. `ServerActor` looks up the target session in its own map and writes the message through it:

```cpp
// src: examples/05-services/01-tcp-chat/server/ServerActor.cpp
void ServerActor::on(SendMessageEvent& evt) {
    auto it = sessions().find(evt.session_id);
    if (it != sessions().end()) {
        *it->second << *evt.message;    // deref: the event holds a shared_ptr, see Events above
        it->second->updateTimeout();    // outbound traffic also counts as activity
    }
}
```

`onInit()` registers only the two events this actor receives — `NewSessionEvent` and `SendMessageEvent`. Events it merely *sends* need no registration.

### `ChatSession` — one client, protocol plus timeout

`ChatSession` composes two qb-io mixins:

```cpp
// src: examples/05-services/01-tcp-chat/server/ChatSession.h
class ChatSession
    : public qb::io::use<ChatSession>::tcp::client<ServerActor>,
      public qb::io::use<ChatSession>::timeout {
public:
    using Protocol = chat::ChatProtocol<ChatSession>;
    // ...
};
```

- `tcp::client<ServerActor>` makes the session the server-side endpoint of a client connection. The `ServerActor` template parameter is the owner type: `server()` returns the managing `ServerActor&`, which is how the session delegates application logic.
- `timeout` is `qb::io::async::with_timeout<ChatSession>`. It schedules a one-shot timer; if `updateTimeout()` is not called before it fires, the framework invokes `on(qb::io::async::event::timer const&)`.

The constructor wires the protocol and arms the idle timer:

```cpp
// src: examples/05-services/01-tcp-chat/server/ChatSession.cpp
ChatSession::ChatSession(ServerActor& server)
    : client(server) {
    this->template switch_protocol<Protocol>(*this);
    this->setTimeout(std::chrono::seconds(120));   // converts to qb::duration; idle clients drop after 120 s
    qb::io::cout() << "New chat client connected" << std::endl;
}
```

`setTimeout` takes a `qb::duration` (a `std::chrono::nanoseconds` span); `std::chrono::seconds(120)` converts implicitly. Parsed messages route by type, and every received frame resets the idle timer:

```cpp
// src: examples/05-services/01-tcp-chat/server/ChatSession.cpp
void ChatSession::on(const chat::Message& msg) {
    switch (msg.type) {
        case chat::MessageType::AUTH_REQUEST:
            this->server().handleAuth(this->id(), msg.payload);
            break;
        case chat::MessageType::CHAT_MESSAGE:
            this->server().handleChat(this->id(), msg.payload);
            break;
        default:
            qb::io::cerr() << "Unknown message type: "
                           << static_cast<int>(msg.type) << std::endl;
            break;
    }
    this->updateTimeout();
}

void ChatSession::on(qb::io::async::event::disconnected const&) {
    this->server().handleDisconnect(this->id());     // notify the room via the owning ServerActor
}

void ChatSession::on(qb::io::async::event::timer const&) {
    this->disconnect();                              // idle too long: close; disconnected fires next
}
```

`this->id()` is the session's `qb::uuid` — the same key the `io_handler` map uses and the identifier carried in every event.

### `ChatRoomActor` — single-owner application state

`ChatRoomActor` is a plain `qb::Actor` with no I/O mixins. It owns the only authoritative copy of chat state:

```cpp
// src: examples/05-services/01-tcp-chat/server/ChatRoomActor.h
std::map<qb::uuid, SessionInfo>  _sessions;   // session_id -> { owning ServerActor id, username }
std::map<std::string, qb::uuid>  _usernames;  // username   -> session_id (duplicate check)
```

Because one actor processes its events sequentially, no locks guard these maps: that is the actor model's guarantee in practice. Authentication validates username uniqueness, registers the user, replies to the joining client, and announces the arrival to everyone:

```cpp
// src: examples/05-services/01-tcp-chat/server/ChatRoomActor.cpp
void ChatRoomActor::on(AuthEvent& evt) {
    auto session_id = evt.session_id;
    auto username   = evt.username;
    auto server_id  = evt.getSource();               // the ServerActor that forwarded this event

    if (_usernames.find(username) != _usernames.end()) {
        sendError(session_id, server_id, "Username already taken");
        return;
    }

    _sessions[session_id] = SessionInfo{server_id, username};
    _usernames[username]  = session_id;

    sendToSession(session_id, server_id,
                  std::make_shared<const chat::Message>(chat::MessageType::AUTH_RESPONSE,
                                                        "Welcome " + std::string(username)));

    broadcastMessage(std::string(username) + " has joined the chat");
}
```

`evt.getSource()` is how the room learns which `ServerActor` owns the session, so replies route back to the right core. `broadcastMessage` builds one `CHAT_MESSAGE` and pushes a `SendMessageEvent` per recipient, each addressed to that recipient's owning `ServerActor`:

```cpp
// src: examples/05-services/01-tcp-chat/server/ChatRoomActor.cpp
void ChatRoomActor::broadcastMessage(const std::string& content) {
    // One heap message, shared by every recipient: the shared_ptr is what makes the event
    // relocatable, and it also replaces one copy per session with one allocation per broadcast.
    auto msg = std::make_shared<const chat::Message>(chat::MessageType::CHAT_MESSAGE, content);
    for (const auto& [session_id, info] : _sessions)
        sendToSession(session_id, info.server_id, msg);
}
```

`on(ChatEvent&)` formats `"username: text"` and broadcasts it; `on(DisconnectEvent&)` erases the user from both maps and announces the departure. Chat broadcasts reuse `CHAT_MESSAGE`; there is no separate broadcast message type.

## Client walkthrough

### `InputActor` — console input outside actor cores

`main` owns a cancellable `LineSource` before starting the engine and passes it by reference to
`InputActor`. Its reader waits outside every `VirtualCore`; on POSIX it watches stdin and a stop
pipe, while Windows uses a supervised relay process so a pending console or redirected-pipe
read cannot hold an actor's teardown. `InputActor` still mixes `qb::Actor` with `qb::ICallback`:
`onInit()` registers the callback, and each loop pass drains at most 16 already-complete lines.
The input core parks for up to 5 ms when idle rather than spinning on an empty queue.

```cpp
// src: examples/05-services/01-tcp-chat/client/InputActor.cpp
void InputActor::on(qb::LoopEvent const &) {
    qb_example::input::Event next;
    for (std::size_t drained = 0; drained < 16 && _input.try_pop(next); ++drained) {
        if (next.kind != qb_example::input::Event::Kind::line || next.text == "quit") {
            shutdown();                              // kill network actor and self
            return;
        }
        if (next.text.empty())
            continue;
        if (next.text.size() > 256) {
            qb::io::cerr() << "Chat message exceeds 256 bytes; line ignored" << std::endl;
            continue;
        }
        auto &evt = push<ChatInputEvent>(_client_id);
        evt.message = std::move(next.text);
    }
}
```

EOF, `quit`, or a read error stops both client actors. A line larger than the event's 256-byte
capacity is rejected before assignment instead of silently truncated. The reader is stopped by
`main` only after `engine.join()`, so no actor joins a blocked input thread during shutdown.

### `ClientActor` — connect, authenticate, reconnect

`ClientActor` mixes `qb::Actor` with `qb::io::use<ClientActor>::tcp::client<>`. The empty `<>` (owner type `void`) is the standalone client form: there is no owning `io_handler`, so `server()` is not available — unlike `ChatSession`, which names `ServerActor` as its owner.

`onInit()` registers the events the client handles and starts the first connect. The connection is awaited in a coroutine, and its outcome comes back as an event. The timeout argument is a `qb::duration` (a `std::chrono::nanoseconds` span), so pass a chrono value, not a bare `double`:

```cpp
// src: examples/05-services/01-tcp-chat/client/ClientActor.h
struct ConnectedEvent : public qb::Event {            // the outcome: the connected socket, or none
    std::shared_ptr<qb::io::tcp::socket> socket;

    explicit ConnectedEvent(std::shared_ptr<qb::io::tcp::socket> connected)
        : socket(std::move(connected)) {}
};
```

```cpp
// src: examples/05-services/01-tcp-chat/client/ClientActor.cpp
void ClientActor::connect() {
    const auto timeout = std::chrono::duration_cast<qb::duration>(CONNECT_TIMEOUT);
    spawn([uri = _server_uri, timeout](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
        auto socket = co_await qb::io::async::tcp::connect<qb::io::transport::tcp>(uri, timeout);
        if (ctx.cancelled())
            co_return;                                // the actor is gone; the socket, if any, closes here
        ctx.push<ConnectedEvent>(socket ? std::make_shared<qb::io::tcp::socket>(std::move(*socket)) : nullptr);
    });
}

void ClientActor::on(const ConnectedEvent &event) {   // runs only on a live actor
    if (event.socket)
        onConnected(std::move(*event.socket));
    else
        onConnectionFailed();
}
```

Do not give `connect` a callback that captures `this`: the connector that runs it belongs to the event loop, so when the actor is killed during the attempt, the callback runs on a destroyed actor.

> **Framework contract vs. the example.** `qb::io::async::tcp::connect()` takes its timeout as a `qb::duration` (`std::chrono::nanoseconds`, per [the canonical time model](../../7_reference/glossary.md)), and both `qb::io::async::callback()` and `ScopedCoroContext::sleep()` accept a `std::chrono::duration`. The checked-in example stores both deadlines as chrono values (`static constexpr auto CONNECT_TIMEOUT = std::chrono::seconds(5);` / `RECONNECT_DELAY = std::chrono::seconds(5);`), passing `std::chrono::duration_cast<qb::duration>(CONNECT_TIMEOUT)` to `connect()` and a `duration_cast<qb::duration>(RECONNECT_DELAY)` into the reconnect coroutine. A chrono literal such as `std::chrono::seconds(5)` can be passed as it is; a bare `double` does not convert to `qb::duration`.

`onConnected` adopts the socket into the client transport, switches on the protocol, and starts the I/O before authenticating:

```cpp
// src: examples/05-services/01-tcp-chat/client/ClientActor.cpp
void ClientActor::onConnected(qb::io::tcp::socket&& socket) {
    _connected = true;

    this->transport().close();                       // reset any prior state
    this->in().reset();
    this->out().reset();
    this->transport() = std::move(socket);           // adopt the freshly connected socket
    this->template switch_protocol<Protocol>(*this);
    this->start();                                   // arm read/write on this core's loop

    authenticate();
}

void ClientActor::authenticate() {
    chat::Message auth;
    auth.type    = chat::MessageType::AUTH_REQUEST;
    auth.payload = _username;
    *this << auth;                                   // serialized by the pipe specialization
}
```

The transport is assigned directly (`this->transport() = std::move(socket)`), not nested through a second `transport()` call. Inbound server messages are handled by type — `AUTH_RESPONSE` flips the `_authenticated` flag, `CHAT_MESSAGE` prints, `ERROR` reports:

```cpp
// src: examples/05-services/01-tcp-chat/client/ClientActor.cpp
void ClientActor::on(const chat::Message& msg) {
    switch (msg.type) {
        case chat::MessageType::AUTH_RESPONSE:
            qb::io::cout() << "Server: " << msg.payload << std::endl;
            _authenticated = true;
            break;
        case chat::MessageType::CHAT_MESSAGE:
            qb::io::cout() << msg.payload << std::endl;
            break;
        case chat::MessageType::ERROR:
            qb::io::cerr() << "Error: " << msg.payload << std::endl;
            break;
        default:
            break;
    }
}
```

Reconnection retries after a fixed delay rather than spinning. The delay is a coroutine bound to the actor, not a loop-owned timer — both the disconnect path and the connect-failure path route through one `scheduleReconnect()`:

```cpp
// src: examples/05-services/01-tcp-chat/client/ClientActor.cpp
void ClientActor::on(qb::io::async::event::disconnected const&) {
    _connected     = false;
    _authenticated = false;

    if (_should_reconnect) {
        scheduleReconnect();
    }
}

void ClientActor::scheduleReconnect() {
    spawn([delay = std::chrono::duration_cast<qb::duration>(RECONNECT_DELAY)](
              qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
        co_await ctx.sleep(delay);                 // cancelled with the actor
        ctx.template push<ReconnectTickEvent>();   // ordinary handler calls connect()
    });
}

void ClientActor::on(const ReconnectTickEvent&) {  // runs only on a live actor
    if (!_should_reconnect)
        return;
    qb::io::cout() << "Attempting to reconnect..." << std::endl;
    connect();
}
```

The connect deadline (`CONNECT_TIMEOUT`) and the reconnect delay (`RECONNECT_DELAY`) are both `static constexpr auto … = std::chrono::seconds(5)` on `ClientActor`; the delay is constant, not exponential backoff.

> **Why it is written that way, and what it used to be.** Both sites above were
> `qb::io::async::callback([this]{ … connect(); }, RECONNECT_DELAY)`. The timed
> `qb::io::async::callback` overload heap-allocates a `Timeout` owned by the **listener**, not by any
> actor: it fires when the loop says so, whatever happened to the actor meanwhile.
> <!-- src: qb/src/qb/io/async/io.h:1865 -->
> The precondition is present in this program: `_should_reconnect` is cleared only by
> `ClientActor::disconnect()`, which nothing here ever calls — when `InputActor` sends
> `qb::KillEvent`, the framework's default kill handling tears the actor down with the flag still
> `true`, and a 5-second timer would still be holding `this`. Adding an `if (is_alive())` guard
> inside such a lambda is **not** the fix: `is_alive()` is a member read
> (`qb/src/qb/core/Actor.h:876-879`), so on a destroyed actor the guard *is* the use-after-free.
>
> `spawn` registers the coroutine in the actor's cancellation scope
> (`qb/src/qb/core/Actor.h:1550-1551`), and `Actor::kill()` cancels that scope
> (`qb/src/qb/core/Actor.cpp:822-842`), so the wait simply stops existing. Note that this is not a
> search-and-replace: a coroutine may not touch actor state after a `co_await`, so the body captures
> only the delay, by value, and everything that reads `_should_reconnect` or calls `connect()` moved
> into the `ReconnectTickEvent` handler. That is the shape — roughly six extra lines per actor, not
> per site. Where you want a handle rather than a coroutine, hold the `std::unique_ptr` returned by
> `qb::io::async::scoped_callback` as an actor member — destroying it cancels the pending callback.
> <!-- src: qb/src/qb/io/async/io.h:1966-1974 -->
> The AddressSanitizer evidence that made this a rule was measured on a pre-3.0 example that carried the shape at eight sites — three runs of three aborted with `heap-use-after-free`, reported inside exactly such a lambda. That program was retired with the rest of the pre-3.0 examples; see [async operations inside actors](../async_in_actors.md) for the mechanism.

## Lifecycle, end to end

1. The server starts: `ChatRoomActor`, two `ServerActor`s, and two `AcceptActor`s come up; each `AcceptActor` binds its port and arms its accept watcher.
2. A client starts: `ClientActor::connect()` runs; on success it adopts the socket, switches on `ChatProtocol`, and sends `AUTH_REQUEST` with its username.
3. The accepting `AcceptActor` raises `on(accepted_socket_type&&)`, picks the next `ServerActor` round-robin, and forwards the socket in a `NewSessionEvent`.
4. That `ServerActor` calls `registerSession()`, creating a `ChatSession` that owns the socket, runs `ChatProtocol`, and holds a 120-second idle timer.
5. `ChatProtocol` parses `AUTH_REQUEST`; `ChatSession::on(Message)` calls `server().handleAuth(...)`, which pushes an `AuthEvent` to `ChatRoomActor`.
6. `ChatRoomActor` registers the user, replies via `SendMessageEvent` → the owning `ServerActor` → the client's `ChatSession`, and broadcasts a join line to every session.
7. Chat lines follow the same path: `CHAT_MESSAGE` → `ChatEvent` → `ChatRoomActor` formats and broadcasts → `SendMessageEvent`s fan back out.
8. On disconnect or idle timeout, the `ChatSession` notifies its `ServerActor`, which pushes a `DisconnectEvent`; `ChatRoomActor` cleans up its maps and announces the departure. The client, if still running, schedules a reconnect.
9. Enter or external shutdown stops the server; `qb::Main::stop()` then `engine.join()` drains
   and joins all cores. EOF only disables interactive console control, leaving a service running.

## Pitfalls

- **`registerSession()` returns a nullable pointer.** Treat it as `ChatSession*` and null-check it; the cap-exceeded and collision paths return `nullptr` after closing the incoming socket. The checked-in example binds `auto* session` and returns early on `nullptr` — copy that shape.
- **One `AcceptActor` binds one URI.** Multiple ports mean multiple `AcceptActor`s. Do not expect a single actor to accept a list of addresses.
- **`transport().listen()` is the low-level call.** It returns `int` (`0` == success) and does not arm the watcher; call `start()` afterward. The mixin's higher-level `bool listen(...)` auto-arms — choose one, not both.
- **No `Protocol::end` here.** Length-prefixed framing means `*this << msg;` sends a complete message. A trailing `<< Protocol::end` belongs to delimiter-based protocols, not this one.
- **`setTimeout` is on the timeout mixin, not the client.** `updateTimeout()` must be called on every meaningful activity (inbound *and* outbound), or the session drops mid-conversation. The example resets it in both `ChatSession::on(Message)` and `ServerActor::on(SendMessageEvent&)`.
- **Console input must never block a core.** A separate cancellable source owns stdin; the actor's
  callback drains ready lines without waiting. The network actor remains on core 1, and main
  stops the reader after engine shutdown even if stdin held an unfinished line.
- **Bad frames are terminal.** `ChatProtocol` calls `not_ok()` for a bad magic/version or a payload beyond either the 64 KiB application ceiling or the I/O limit. It never allocates from an untrusted announced length while the body is incomplete.
- **A `this`-capturing `qb::io::async::callback(f, delay)` is a dangling timer, and an `is_alive()` guard does not save it.** The timer is owned by the listener, not by the actor, so it fires after `~Actor()`; the guard is a member read, which makes the guard itself the use-after-free. This example's reconnect path used to have that shape and no longer does — it waits with `spawn(...)` + `co_await ctx.sleep(d)` and wakes the actor with a `ReconnectTickEvent`. Where you want a handle rather than a coroutine, hold a `qb::io::async::scoped_callback` as a member. See [Reconnection](#client-walkthrough).
- **Never put a bare `std::string` in an event.** Events are relocated with `memcpy` and the source destructor never runs, so a payload member may hold no pointer into its own storage — which a short `std::string` does on libstdc++. `SendMessageEvent` used to carry its `chat::Message` (and therefore that string) by value, across a core boundary, on every delivered line; it now carries a `std::shared_ptr<const chat::Message>`. Use `qb::string<N>` for bounded text or put the data on the heap behind a `std::shared_ptr`, as every other event on both sides of this example does. And note the second half of the rule: boxing makes the *event* relocatable, not the *pointee* owned — do not mutate a payload after publishing it to another core.
- **Timeouts are `qb::duration` now, not `double`.** `qb::io::async::tcp::connect()` takes a `qb::duration`; `qb::io::async::callback()` and `ctx.sleep()` take any `std::chrono::duration`. The checked-in client uses chrono constants (`CONNECT_TIMEOUT`, `RECONNECT_DELAY`, both `std::chrono::seconds(5)`), passing a `std::chrono::duration_cast<qb::duration>` of each. New code should likewise pass a chrono literal such as `std::chrono::seconds(5)`; a bare `double` does not convert to `qb::duration`. See [Async I/O inside actors](../async_in_actors.md). <!-- src: qb/src/qb/system/time.h:96 -->

## See also

- [Network-enabled actors](../network_actors.md) — the `qb::io::use<>` mixins (`acceptor`, `io_handler`, `server`, `client`) in depth.
- [Async I/O inside actors](../async_in_actors.md) — `qb::io::async::callback`, timers, and the event loop.
- [Custom protocols](../../3_qb_io/protocols.md) — the `AProtocol` framing contract and `pipe<char>::put<T>` serialization.
- [Message broker analysis](./message_broker_analysis.md) — a related multi-actor networking example.
