# Changelog

All notable changes to qb are documented here. The format is based on
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project adheres to
[Semantic Versioning](https://semver.org/). See [VERSIONING.md](./VERSIONING.md) for the compatibility
policy.

## [Unreleased]

### Added

- **`tcp::connect_with_socket()` takes `verify_peer` (Huly QB-1284).** The awaited connect on a socket of the caller's
  always verified a TLS server; the callback form and every other awaited connect let the caller say. The argument is
  the last one and defaults to `true`: a call written for 3.3.0 does what it did.

- **A standalone io object derived from `qb::io::async::destructible_in_handlers<T>` may be destroyed in any of its
  handlers (Huly QB-1284).** An io object must not be destroyed inside its own handlers but in `on(event::dispose&&)`,
  the last one: the frame of qb that ran the handler reads the object after the handler returns -- the message counter
  after `on(message)`, the rest of `dispose()` after `on(event::disconnected&&)`, the read pass after `on(event::eof&&)`
  or `on(event::pending_read&&)`, the drain of a `close_after_deliver()` after its `on(event::eos&&)`, the frame that
  contains what a handler throws. That stays the rule for every type that does not opt in. The opt-in has one spelling:
  the class named to qb's io template derives publicly from the new base (`<qb/io/async/destructible.h>`) and names
  itself to it, as a class names itself to `std::enable_shared_from_this<T>` -- `class Client : public
  qb::io::use<Client>::tcp::client<>, public qb::io::async::destructible_in_handlers<Client>`.
  It covers a STANDALONE object: the class named to `io<T>`, `tcp::client<T, Transport>`, `tcp::ssl::client<T>`,
  `udp::client<T>` or `udp::server<T>`. Such an object may be destroyed -- `delete`, the `reset()` of the `unique_ptr`
  that owns it -- in `on(message)` (through qb's stream and datagram protocols -- a TLS client's
  `on(event::handshake&&)` is called that way), `on(event::pending_read&&)`, `on(event::eof&&)`,
  `on(event::pending_write&&)`, `on(event::eos&&)`, `on(event::disconnected&&)`, `on(event::dispose&&)` and its own
  `with_timeout` timer's `on(event::timer&)`, and in what they call. It then gets no later handler of that dispatch, no
  `on(event::disconnected&&)`, no `on(event::dispose&&)` and no close after its peer: its destructor stops its watcher
  and closes its socket, as a destruction outside every handler does. So may the code of the program that qb runs for
  the object outside its handlers: the destructor of a protocol qb ends -- those a dispatch retired, ended once it
  returns, those a `clear_protocols()` or a `reset_for_reconnect()` ends at once, those the end of a `protocol_pass()`
  ends --, and what the call a `protocol_pass()` is held across runs; the pass of such an object is a frame of it too. A
  protocol's constructor, `getMessageSize()`, `reset()` and `not_ok()` destroy nothing: qb reads the object after them
  -- the first runs in `switch_protocol()`, also from the constructor of qb's client templates, where no frame can be
  made of an object not yet constructed. What a handler throws after it destroyed its object is logged as that -- "its
  object was destroyed by it" --, for a connection and for a datagram object alike, `on(event::disconnected&&)` and
  `on(event::dispose&&)` included, and nothing of the object is read. TLS context callbacks (`on_verify`, `on_keylog`
  and `on_sni`) must keep the object alive until the TLS library returns. Four forms are refused with a message of the
  base's that says what to write: a base that is not public; a class that is no io object the opt-in covers (an
  `input<>`, an `output<>`, a `buffered_io<>`, a file or directory watcher, a mixin -- those are still destroyed in
  `on(event::dispose&&)` only); a class derived from the one named to qb's template that names itself (qb calls the
  handlers of the class named: that class is the one to derive); a server's session (it is shared-owned, and its io
  dispatch holds a reference to it). Three more are refused by the compiler's own access error: a class that names
  another class's base, or reaches the base through a class template of the program's, has no constructor -- only `T`
  constructs `destructible_in_handlers<T>` --, nor has a class derived from the base's own base,
  `detail::handler_destructible`, directly -- only `destructible_in_handlers<T>` constructs it. For the same reason a
  class that opted in and is an aggregate is default-initialized with `Client c;`. A subclass inherits the non-virtual opt-in
  shown above. A virtual base also works for `Client` itself. A subclass cannot initialize that virtual base because
  only `Client` can construct it. A debug build checks that a pass or frame ends before its enclosing frame while
  the object is alive. The functions of qb that run the handlers, or code of the program for the object -- the io
  dispatch, `dispose()` (outside a dispatch, from
  `disconnect_now()`), the timer, `clear_protocols()`, `reset_for_reconnect()`, a `protocol_pass()` -- hold a frame of
  the object: a record on the frame's own stack, which the object points at and the base's destructor marks, for every
  frame the object is under; every place that reads the object after a handler returns, after a function that ran one,
  or after a protocol's destructor, reads its frame's record first and returns, reading nothing of the object, its
  protocols or the event. The object's pointer is never null: under no frame it points at one constant record. A
  function of the class's own that calls what may destroy the object -- `disconnect_now()` -- holds a `frame`
  (`destructible_in_handlers<T>::frame`) and reads its `destroyed()` before the object. A protocol of one's own ends its
  `onMessage()` with the call of the handler, as qb's stream protocols do. What it costs an object that opted in: a
  pointer; a frame made and ended by a dispatch; one test a message; one test after a notification handler, compiled
  only for a class that declares it; a test after each destructor where protocols end -- a clear, a pass, a reconnect's
  reset, a dispatch that retired some --, off the path of a dispatch that ends none. qb's client templates do not derive
  from the base: the opt-in is per type. A QUIC endpoint answers the same act otherwise: destroyed under one of its
  frames, it stops the process (under Fixed). A type that is not derived from the base compiles none of it: each test is
  under `if constexpr` on the base, a statement it changes is kept as it was in the other branch, and its three frames
  are a constant -- the same size and the same object code (a translation unit holding a TCP client with a timer, a TLS
  client, a datagram object with a timer and a TCP session and its server: with Apple clang 21 `-O3` the object file is
  byte-identical to the one compiled before this change, with g++ 16.2 `-O3` the assembly is the same, instruction for
  instruction; the same unit, with a client that opens a `protocol_pass()`, clears its protocols, switches one in,
  resets itself for a reconnect and disconnects at once, compiled by g++ 14.2 `-O2` and `-O3`: byte-identical).
  Witnessed in `qb-io-test-system-destroyed-in-handler` (a destruction in each handler at each place, a throw after it,
  and a datagram object's log line for it, a slice a resume asked for, frames of the class's own and nested loop runs,
  an owner that shares it, a new object built at the destroyed one's address, a dispatch its loop killed, an object that
  is not destroyed, classes that declare one notification handler, a type that does not opt in, a class derived from one
  that opted in, the base written virtual, `udp::server` and `udp::client`; the destructor of a protocol that destroys
  the object, or runs the loop in which its timer does, at each place qb ends one, a pass held across a call that
  destroys it, the log of a teardown hook that destroyed its object, then threw), in
  `qb-io-test-system-tls-read-wants-write` (over TLS: the `pending_write` of a renegotiation the read drives, under a
  dispatch its loop killed too, and of a write a first handshake holds, the `eof` of a slice a resume asked for,
  `on(event::handshake&&)`), and by six units that must not compile, each beside the same unit written the honoured way
  (`qb-io-test-unit-destructible-*`).

- **A connect's completion may take its error, typed, and `tcp::resolve_endpoints()` keeps the resolver's answer (Huly
  QB-1284).** In 3.3.0 a callback form of `qb::io::async::tcp::connect()` was handed, on a failure, an empty socket
  and nothing else: the thread's last error it could read was left by the connector's own teardown, not by the failure
  (under Changed), and a name the resolver refused could not be told from another failure. A completion invocable with
  `(Socket &&, std::error_code const &)` is now called so by every callback form (`connect` x4, `starttls_connect`
  x2), and preferred where a callable accepts both shapes (a generic lambda): the code is empty for a connected socket,
  else exactly what a coroutine awaiter's `error()` (under Changed) answers for the same failure -- what TLS recorded,
  the resolver's answer for a name that resolved to no address, else the system's error of the attempt that ended the
  run. It reads no slot another call can write. A completion taking `(Socket &&)` is called as before; the thread's
  last error it reads is now the connect's own (under Changed): for a name the resolver refused, EADDRNOTAVAIL on POSIX
  (an `EAI_*` code cannot travel in `errno`; `EAI_SYSTEM`'s own error when that is the answer), the resolver's system
  code on Windows. A callable that takes neither shape is refused by a `static_assert` that names the two; the callback
  forms take anything but a duration as their completion, so `co_await connect<transport::stcp>(uri, 5s)` still selects
  the coroutine form. `qb::io::tcp::resolve_endpoints(af, host, port, std::error_code &ec)` is new: `ec` is empty
  when an address of the family came back; on POSIX, `EAI_SYSTEM` is the thread's error in `std::system_category()`
  and any other `getaddrinfo()` answer its `EAI_*` code in the new `qb::io::resolver_category()` (name "qb.resolver",
  message `gai_strerror()`'s, never destroyed); on Windows the answer, a system code, in `std::system_category()`;
  a name resolved with no address of the family, EADDRNOTAVAIL. The three-argument form calls it and drops the
  code. The comment of `socket::resolve_i()` now says what it always returned: `getaddrinfo()`'s answer, not a count.
  Witnessed in `qb-io-test-system-tls-close-notify`: `ATypedCompletionIsToldWhatTheAwaiterTellsForEveryFailure`
  (a refused connect, no address to try, a name the resolver refuses, a certificate refused, a context that
  is not ok, a deadline, a STARTTLS refusal: the completion's code equals the awaiter's `error()` on each) and
  `TheResolversAnswerIsTypedAndTheOneArgumentFormIsUnchanged`.

- **`<qb/io/tcp/ssl/error.h>`: the error codes a TLS connection ends with, and a TLS socket's record of its failure
  (Huly QB-1284).** A new header, with no OpenSSL in it, whose two categories are compiled into qb-io with or without
  TLS. It declares the scoped enumeration `qb::io::ssl::error` -- `stream_truncated`, `unspecified_system_error`,
  `unexpected_result`, `handshake_not_completed`, `setup_failed` --, an error-code enumeration
  (`std::is_error_code_enum`, `make_error_code()`), so `event.error_code == qb::io::ssl::error::stream_truncated`
  compiles and an `int` does not compare with it; its category `qb::io::ssl::stream_category()`, named
  "qb.ssl.stream"; `qb::io::ssl::openssl_category()`, named "qb.ssl", whose value is OpenSSL's packed error code; and
  `qb::io::ssl::failure_marker`, the value a TLS call leaves in the thread's last socket error when it records a
  failure. `qb::io::tcp::ssl::socket` gains the two readers of that record, `tls_failure()` and
  `tls_failure_message()`. What tells these codes and what each means is under Changed (a TLS failure told in
  `event::disconnected`), `setup_failed` under Fixed.

- **The QUIC streams this side may still open are readable, and a raise of their limit is told (Huly QB-1284).**
  QUIC's stream limit is cumulative -- the peer raises it with MAX_STREAMS as streams end (RFC 9000 section 4.6) --
  and in 3.3.0 nothing said how much of it was left or when it rose: an open past it threw, and the only way to wait
  was to try the open again. `endpoint::bidirectional_streams_left(connection_id = 0)` and
  `unidirectional_streams_left(connection_id = 0)` read ngtcp2's count, `[[nodiscard]]`, `noexcept`, a
  `std::optional<std::uint64_t>`: 0 when the credit is spent AND for a connection that is not up -- before a start,
  after its transport failed, closing, draining, ended with no CONNECTION_CLOSE (an idle timeout), an id naming none,
  at `connected` too when the peer's close came with the handshake -- and before the peer's transport parameters
  arrive, which the value cannot tell apart (1 and more always come from a live connection); no value when the
  backend does not tell its credit, which 0 would misread as "none left". The new
  `event::stream_limit_raised { connection_id; direction; limit; }` tells each raise with the new cumulative limit
  through every facade (`on(event::stream_limit_raised)`), queued with the other events, never from inside ngtcp2's
  callbacks: once right after `connected`, on both sides, for the limit the peer's transport parameters set, then
  once per MAX_STREAMS that raises it; nothing is told while no stream ends. An open past the limit still throws
  `std::runtime_error` ("ngtcp2 stream open failed with -206"), nothing opened, the connection intact: read the
  credit first, and wait for the raise at 0. The backend gains
  `local_streams_left(connection_id, direction)`, public and not virtual, answered through a protected hook a backend
  overrides, `do_local_streams_left(connection_id, direction, backend_hook)` (default: no value; such a backend tells
  no raise either) -- `backend_hook` is a type 3.3 does not declare, so no function of a backend written against 3.3 is
  taken for the hook, whatever its name and signature --, and `backend_event::kind::stream_limit_raised`: a custom
  backend rebuilds for the extended vtable. Witnessed in
  `qb-io-test-system-quic-endpoint-loop`
  (`QuicStreamLimit.TheCreditReadsWhatIsLeftAndARaiseIsToldWithTheNewLimit`: a server allowing 2, the credit reads 2,
  1, 0, the third open throws and the connection stays, a stream ended at both ends raises the limit to 3, told once;
  `AConnectionThatIsNotUpReadsNoCredit`) and in `qb-io-test-unit-quic-adapter`
  (`ABackendThatKeepsTheDefaultTellsNoCreditNotZero`).

- **`timer_awaiter::wake()`: the owner of a `sleep()` ends it before its time (Huly QB-1283).** The awaiter that
  `qb::io::async::sleep()` returns can be kept by what awaits it -- a local of the coroutine, a member of an awaiter of
  its own -- and `wake()` ends the wait from there: it stops the timer, then wakes the coroutine once, from the
  scheduler's next drain as when the timer fires, never inline. Called after the timer fired, a second time, or on a
  `sleep(0)` -- a yield, not a timer, which still yields when it is awaited --, it does nothing; called before the
  coroutine suspends, a timed sleep does not suspend. The frame may be destroyed after it: its destruction takes back
  what was queued. On the thread that awaits only: a call from another thread is a data race on its loop and its
  scheduler, forbidden and not checked. In 3.3.0 the only way was `awaiter_base::on_event_ready()`, libev's own entry,
  which leaves the timer armed, so a timer that fires before the frame runs can wake it a second time. Witnessed in
  `qb-io-test-unit-awaiter-protocol` by six cases: a sleep woken before its timer (resumed once, at the next drain,
  the timer stopped), the timer and the wake in either order, a frame destroyed after the wake by `cancel_spawned()`,
  one destroyed with the task that held it, a sleep woken before it is awaited (it does not suspend, no timer armed)
  and a woken `sleep(0)` (it still yields once).

- **`protocol_pass()` on `qb::io::async::io`, `qb::io::async::input` and `qb::io::async::buffered_io`: a protocol run
  outside the read loop is not destroyed under its own member function (Huly QB-1278).** `clear_protocols()` called
  from the read loop's dispatch retires the protocols and ends them once that dispatch has returned (under Fixed);
  called anywhere else, it destroys them before it returns. But a session also runs its protocol from
  `on(event::pending_write&&)` or `on(event::eos&&)`, from a timer or from its own public interface, and such a call
  may reach application code -- an observer, a completion callback, a lifecycle hook -- that clears, then go on: the
  protocol was destroyed under it. `[[nodiscard]] auto protocol_pass() noexcept` returns an object under which a clear
  retires instead, as under the dispatch; held across the call (`const auto pass = this->protocol_pass();`), it ends
  what was retired when it is destroyed. Passes nest, with each other and with the read loop's dispatch, and the
  outermost on the stack ends the protocols, the dispatch flag raised as for any retired protocol; a
  `resume_reading()` a protocol's destructor makes there asks the loop for what the suspension retained, and a
  dispatch the component refused while they ended is asked for again once the ending is over. A pass changes nothing
  else -- the component is still dispatched under it, its teardown is not held -- and costs an increment and a
  decrement when nothing is cleared. It is one call's scope, an automatic object of the function that runs the
  protocol: the type refuses a copy, a move and an unqualified `new`; it must not be placed in an object that outlives
  the call nor held across a coroutine's suspension, and a build with assertions stops when a component is destroyed
  under one. Code that opens no pass sees no change: a clear outside any pass destroys before it returns.

- **`pause_reading()`, `resume_reading()` and `reading_paused()` on `qb::io::async::io` and `qb::io::async::input`: a
  component suspends and resumes its reading (Huly QB-1270).** A handler that cannot take the next message yet -- a
  request it must finish first, a full consumer behind it -- had only `stop()`, which stops the watcher whole (nothing
  is written either) and does not end the read pass under way. `void pause_reading() noexcept`, called from the
  handler of a message, makes that message the last of its read pass -- it is consumed whole, what follows stays in
  the input buffer --; called from anywhere else, no message is delivered from then on. Readability is no longer
  watched, so a peer that keeps sending fills the socket's buffer and is slowed down by its own transport; writing
  goes on, and an answer the socket takes only in part leaves too: the write pass watches writability for what it
  leaves queued, readability staying unwatched. `void resume_reading() noexcept` watches readability again and hands
  what the suspension retained to the protocol from the loop, in a dispatch it asks for, before anything is read
  again -- never from inside the call --; a peer's end of stream is seen after it, once.
  `[[nodiscard]] bool reading_paused() const noexcept` says whether reading is suspended. A suspension lasts until
  the resume or the end of the connection: `dispose()` clears it once `on(event::disconnected&&)` has returned, and so
  do `reset_io_state()` and `reset_for_reconnect()`, so a client that connects again reads. `start()` neither makes
  nor ends one: a `pause_reading()` made in a session's constructor holds from the first start, and a `stop()` and a
  `start()` leave a suspension; a `start()` asks again for the dispatch a resume had asked for, when a `stop()`
  dropped it or the resume was made while stopped. `ready_to_read()` has no effect under a suspension.
  `close_after_deliver()` and its lingering close go through it; after a `disconnect()` what was retained is never
  delivered. A peer that closes is learned of at the next write or at the resume, not before: an inactivity timeout
  bounds that wait. A resume asks for a dispatch only when the suspension held something the protocol has not seen:
  an incomplete message waits for its next octets and calls no handler again, from `on(event::pending_read&&)`
  included. Over TLS a handshake under way is read until it completes, and the application data those reads bring is
  retained up to the read cap, which ends the connection as it does for any read; nothing else is read, whatever the
  component writes meanwhile. Stream transports only: the calls do not compile on a datagram transport, whose
  every read is one datagram. An acceptor is an `input<>` whose read accepts a connection: a server that suspends its
  reading accepts nothing -- the connections wait in the listen backlog -- until it resumes. A component that never
  suspends pays one byte of state.

- **`qb::io::tcp::ssl::socket::close_notify()`, `quiet_shutdown()` and `mark_cut()`: the TLS end of stream, sent or
  withheld (Huly QB-1270).** `bool close_notify() noexcept` writes this side's `close_notify` alert once and never
  waits for the peer's -- OpenSSL's fast shutdown --; it answers whether the alert was handed to the socket and leaves
  the socket's blocking mode as it is (on a blocking socket the alert waits for room as a write does). It sends
  nothing while no session is established or a handshake message is in flight (before the handshake completed, after
  a fatal TLS error, during a renegotiation), after a socket error (a reset) that `read()` or `write()` met, on a
  stream marked cut, or while OpenSSL still holds a record it could not write whole; a peer whose own alert was read
  is answered. `void quiet_shutdown() noexcept` ends this side of the session without the alert, now and for a later
  `disconnect()`: for a stream that is cut rather than ended. It sets no OpenSSL quiet-shutdown mode.
  `void mark_cut() noexcept` marks a stream that goes on and must not end as whole: reads and writes continue, and
  whoever ends it sends no alert. `disconnect()` sends the alert as `close_notify()` does, on a socket it makes
  non-blocking (under Changed); qb-io decides which of the three its own closes call.

- **`qb::io::tcp::ssl::socket::release_handle()` gives a TLS socket's descriptor away with its `SSL` object detached
  from it (Huly QB-1270).** `socket_type release_handle() noexcept` hides the one inherited from `tcp::socket`, which
  left a healthy `SSL` object bound to a descriptor the socket no longer owned (under Fixed): the socket BIO is freed
  first (the descriptor stays open) and the connected state cleared, so a `read()` or a `write()` afterwards fails.
  Nothing is written: call `close_notify()` first to end the TLS stream. qb-io calls it when the io object that owns
  the socket ends its own connection and the loop takes the descriptor.

- **`qb::io::tcp::ssl::socket::read_wants_write()`, `write_wants_read()`, `rehandshaking()` and `handshaking()`: the
  direction a TLS read or write waits for when it is not its own, and a handshake under way (Huly QB-1270).**
  `[[nodiscard]] bool read_wants_write() const noexcept` is true after a `read()` that answered `-1` with a
  would-block because it must write first -- a handshake message answering what it read, a server's handshake
  flight -- and the socket could not take that write: read again when the socket can take a write. The next `read()`
  lowers it whatever it answers, data included. `[[nodiscard]] bool write_wants_read() const noexcept` is true after
  a `write()` that answered `0` because OpenSSL waits for the peer's next handshake message: write again once a read
  has taken it. It is meaningful right after that answer only, as `handshake_wants_write()` is after
  `handshake_status()` answered `0`: a write that succeeds does not lower it. Both are what the last call left, read
  with no I/O. `[[nodiscard]] bool rehandshaking() const noexcept` is true while a handshake is
  under way on a connection whose first one completed -- a TLS 1.2 renegotiation, a TLS 1.3 post-handshake message
  being taken or answered --, during which OpenSSL takes the peer's application data from `SSL_read()` alone.
  `[[nodiscard]] bool handshaking() const noexcept` is OpenSSL's `SSL_in_init()` whether the first handshake
  completed or not: what the transport still has to read while its component's reading is suspended. The io objects
  act on the four (the defects they close are under Fixed); a socket driven by hand does the same.

- **A TCP session reads and sets its transport's buffer caps: `max_write_buffer_size()`, `set_max_write_buffer_size()`,
  `max_read_buffer_size()` and `set_max_read_buffer_size()` on `qb::io::async::tcp::client` (Huly QB-86).** The
  session -- what `qb::io::use<S>::tcp::client` and `use<S>::tcp::ssl::client` build on, the server-associated form
  and the standalone one alike -- holds its transport as a private base, and in 3.3.0 re-exposed only `in()`, `out()`
  and `transport()`: neither the session nor a protocol over it could read or set the caps its transport enforces
  (`set_max_read_buffer_size()` on a session did not compile). The four are public now, as they are on the QUIC
  stream and the UDP transport. The write cap is the one `publish()` enforces by disconnecting the peer
  (`disconnect_reason::buffer_overflow`; `QB_MAX_WRITE_BUFFER_SIZE` by default): lowered below what is already queued,
  the next `publish()` disconnects. The read cap is the one `read()` enforces (`QB_MAX_READ_BUFFER_SIZE`, 200 MB, by
  default): set while the session is connected, it is the one its next read obeys -- the session reads up to it, and
  once its input buffer holds that much with no message consumed, the next read is refused, whether more octets or
  the peer's end of stream brings it, and the session ends with `disconnect_reason::buffer_overflow`, not as closed by
  its peer (what a cap means for a read: under Fixed). A cap of 0 refuses every read. A member of the same name a
  derived session declares hides them. A client has the four where its transport has them, as `qb::io::stream`, the base
  of every shipped transport, has. A transport of the program's that has not is taken as in 3.3.0: `publish()` reads the
  `max_write_buffer_size()` it has, or the session's own.

- **`qb::io::transport::stcp::held_input()` and `last_read_filled()`: the decrypted octets a TLS transport holds that
  no read has taken (Huly QB-86).** `std::size_t held_input() const noexcept` is OpenSSL's `SSL_pending()` for the
  transport's session, 0 without one. A TLS record is decrypted whole, so a `read()` with less room than the record --
  a read never goes past the read cap -- leaves the rest inside the session, where no readiness of the socket
  announces it. `async::io` and `async::input` read it on their own (under Fixed); a component that drives `read()`
  itself calls it again, once its input buffer has room, while `held_input()` is not zero.
  `bool last_read_filled() const noexcept` says whether the transport's last read of the socket filled the place it
  asked for -- the only read that can leave octets of its record behind --, and the two bases test it before they
  ask `held_input()` after a read. A transport of your own that buffers below its descriptor says so with
  `static constexpr bool holds_input = true;` (Huly QB-1284) beside its `held_input()`, which counts only octets its
  next `read()` with room takes -- a component is dispatched again only after a read that took octets, so held input
  that no read takes is asked for once, by `start()` or `ready_to_read()`, and never again --, and may have a
  `last_read_filled()` too (without it the bases ask `held_input()` after every read that took octets). Neither member
  is called without that line: a transport of 3.3.0 may have one for a use of its own, and one built on
  `transport::stcp` is served by what `stcp` answers. The async base must be able to name the line -- public, or the
  base a friend as `async::tcp::client` makes it -- or it is taken for absent, silently.

- **`qb::deadline_at(qb::mono_time)`: a `qb::deadline` built from an instant of the monotonic clock (Huly QB-1199).**
  The typed spelling of `deadline{...}`: `qb::deadline_at(qb::mono_now() + 2s)`, `qb::deadline_at(qb::mono_time::max())`
  for a deadline never met, an instant before the clock's epoch for one already past. Why `at_ns` is no longer a date:
  under Changed.

- **GCC 13 is a supported compiler: CI builds qb and runs its suite with it on every push (Huly QB-1284).** It is the
  default of Ubuntu 24.04, and no row of the `cmake` workflow built qb with it: `ubuntu-gcc13-cxx20-release` does. QUIC is
  built with it by `quic-static-vcpkg`.

- **CI builds qb without its logger too, and runs its suite (Huly QB-1284).** `QB_WITH_LOGGING=OFF` was built by no row:
  `ubuntu-clang-cxx20-release-nolog` does. A name that only a log line reads (one in 3.3.0) warned there, and does not.

- **Where qb's own CI runs qb-io's QUIC cases: the macOS row of the `cmake` workflow, and on Linux the
  `quic-static-vcpkg` workflow alone (Huly QB-1284).** What this release says of QUIC is witnessed where QUIC is
  built. The macOS row of `cmake` builds it, with Homebrew's libngtcp2, and runs the QUIC suites; since this release
  it also runs the per-backend matrix, under `select` and `poll` -- kqueue is its default --, whose members include
  `quic-endpoint-loop` and `quic-native-alloc-failure`. The Ubuntu rows of `cmake` and the ASan, TSan and coverage
  workflows run on an image whose libngtcp2 has no OpenSSL helper: QUIC stays off there, and of the QUIC binaries
  they run `quic-handshake` alone, for its two cases of a build without QUIC. On Linux the QUIC cases run in
  `quic-static-vcpkg`, one x64 row that links them against pinned static archives: every entry the `quic` label
  selects but two configure-time contracts, at least eight, each executed and none skipped, where 3.3.0 linked one
  test. No workflow of this repository runs on Windows: a QUIC case's verdict under a sanitizer, or on Windows, is
  held by no lane of this repository.

- **An installed qb built with QUIC is consumed on Linux in CI, its OpenSSL-major comparison read on real ELF
  libraries in both senses (Huly QB-1219).** An installed qb built with QUIC compares, at its consumer, the OpenSSL
  that `libngtcp2_crypto_ossl` links with the one the consumer links, read from the libraries' dependency lists, and
  on two majors -- they crash at the first QUIC handshake -- reports qb not found, with the remedy (under Changed).
  The new `installed-quic-consumer` job of the `install-consume` workflow builds and installs qb with QUIC required
  in an Ubuntu 26.04 container, the first LTS whose archive carries libngtcp2's OpenSSL helper, and the new
  `scripts/check-installed-quic-openssl.sh --prefix <installed qb> --work <scratch directory>` consumes the prefix.
  With the system's libngtcp2 and OpenSSL on one major, qb is found and nothing is said, the readings the installed
  `FindNgtcp2.cmake` made are not empty and equal the script's own (`readelf -d`, and through its `objdump -p`
  fallback, readelf made to fail), and the consumer builds, runs and loads `libngtcp2_crypto_ossl` and one libssl and
  one libcrypto major (`ldd`). With each of the four libraries alone on the next major -- the helper's libssl, its
  libcrypto, the consumer's libssl, its libcrypto -- and both of each side (stand-ins the script builds), qb is not
  found, the reason naming the majors and the side's remedy. The script runs on macOS too (Mach-O,
  `DYLD_PRINT_LIBRARIES`); a prefix holding no qb installed with QUIC is refused (exit 2), nothing to prove.

- **Create an actor on another core while the engine runs: `qb::spawn_on` and `qb::Spawner` (Huly QB-54).**
  `Main::addActor` works before `start()` only and `Actor::addRefActor` creates on the caller's own core, so an
  elastic pool or a shard placed on a core with room needed a hand-written factory actor per core.
  `co_await qb::spawn_on<A>(ctx, core, timeout, args...)` (`<qb/core/patterns/spawn.h>`, in `<qb/patterns.h>`) asks
  the `qb::Spawner` service of `core` -- add one, before `start()`, to each core that accepts run-time creation -- to
  run `addRefActor<A>(args...)` there: the core's own admission, constructor and `onInit()`, on its own thread. It
  yields a `qb::spawn_result` (`id`, `status`; `true` only for `spawned`): `spawned` with the id once the actor is
  active; `refused` when the core admitted nothing (no slot, a service of that tag already there, teardown, a
  constructor that threw -- the `Spawner` contains it and the core runs on --, an `onInit()` failing before its first
  suspension, whose admission the core rolls back); `not_ready` with the id when its init failed after suspending,
  outlasted the timeout, or was still running when the `Spawner` was killed or ended; `unreachable` when no `Spawner`
  took the request and nothing was created -- at once, nothing sent, when none holds that core's service id (none
  added there, a core the engine does not run), and a `Spawner` built on the core after the request left creates
  nothing for it. The timeout is the `Spawner`'s wait for the actor's `onInit()`, on the target core's clock, itself
  bounded by that core's activation deadline (`qb::VirtualCore::activation_deadline_ns`, 5 s by default); zero or
  less sets no deadline of the `Spawner`'s. The caller sets none of its own: it returns the `Spawner`'s answer however
  late a stalled host delivers it, an answer that says what the actor is when it is written (`not_ready` for one that
  ended itself first). While it waits, its core reads every 100 ms, at the head of a pass, whether the `Spawner` it
  asked still exists (`detail::spawner_watch_period`; a parked core wakes for it); once that one is gone it returns
  what the request records -- `not_ready` and the id of an actor created, `refused` when the core admitted nothing,
  else `unreachable`. The request leaves at the caller's next pass, so a call from an `onInit()` finds every core's
  actors built; a caller killed meanwhile gets `cancelled_error`. The arguments are taken by value and moved into a
  type-erased factory behind a `shared_ptr` -- only its pointer crosses the mailbox, so any movable argument works, a
  `std::string` included -- and are pinned in the frame at their own alignment, as `ask_emplace` pins them (Huly
  QB-213); a `qb::SpawnRequest` copied to two `Spawner`s constructs its actor once. No actor pointer crosses a core.
  The caller registers `qb::SpawnRequest` and resolves it (`resolve_ask`), as for any `qb::ask` exchange; one that
  does not hears no answer, waits for as long as the `Spawner` lives, then returns `not_ready` and the id. The
  `Spawner` owns nothing it creates. Killed, it answers the requests still waiting, with the id, creates nothing more,
  kills nothing but its waits, and is read as gone only once every core it answered has read what it sent; one that
  ends without answering -- its core stopping on an error, its engine stopped -- leaves the caller what the request
  records. One limit: two engines alive at once in one process that both run a `Spawner` on the same core index hold
  the same id, and a `spawn_on` whose own engine has none there, or whose `Spawner` ends without answering, waits for
  as long as a `Spawner` of the other engine born before the request lives. Witnessed in
  `qb-core-test-system-spawn-on`.

- **An actor test kit: `<qb/testkit.h>`, namespace `qb::test` (Huly QB-57).** Every test of actor code had the same
  scaffolding -- an engine, a hand-written driver actor, `std::atomic` globals, a stop, a join, a `hasError()` --
  rewritten in each file. `qb::test::TestKit` owns a `qb::Main` and runs ONE scenario, a
  `task<void>(qb::ScopedCoroContext)` coroutine, on a driver actor it adds itself; `kit.add<A>(core, args...)` adds an
  actor under test. The engine stops the moment the scenario returns or throws, and `run()` returns a
  `qb::test::RunResult` (`completed`, `timed_out`, `engine_error`, `error`, `describe()`). A watchdog (10 s by default;
  `qb::duration::max()`: none) stops the engine if the scenario never ends, and its verdict is final: `timed_out`,
  never also `completed`. It waits on the monotonic clock, so neither a step of the time of day nor a mock of
  `system_clock::now()` moves it (Huly QB-1227). A run whose engine stops before its scenario ends -- the scenario
  stopping it while it waits, another actor's exception on the driver's core, an engine that refuses to start --
  returns then, with `completed` false ("the scenario did not run to its end"), instead of waiting out its watchdog;
  an error on a core other than the driver's ends nothing: the scenario runs on, to its end or to the watchdog, and
  `engine_error` says so. `kit.probe<Events...>(core)` adds a `qb::test::TestProbe<Events...>`, which records a copy
  of every event of the announced types it receives, one FIFO per type; its id is the destination handed to the
  actors under test. `co_await qb::test::expect<E>(ctx, probe, timeout)` yields the next recorded `E` as a
  `std::optional<E>` -- at once when one waits, else the first to arrive, empty at the deadline -- and
  `qb::test::expect_none<E>(ctx, probe, window)` is true when none arrived, consuming nothing. Both are a `qb::ask` of
  the probe through one non-template exchange, so a probe may live on any core; the exchanges a scenario asks other
  actors with are named to `run<Asks...>()`. The probe's clock is the only one: the asker sets no deadline and takes
  the probe's answer however late a stalled host delivers it, and the probe answers the end of a window once it has
  read every event addressed to it that had reached its core by then. Nothing is dropped: an event handed to an
  expectation is lent until the asker acknowledges it, withdraws the expectation or is gone, and no clock ends a loan;
  an expectation the scenario abandons (the losing branch of a `when_any`) is withdrawn as its frame ends, what it was
  lent going back to its place in the queue; the probe watches every asker, so a dead one's waiters and loans are let
  go of the same way. `expect` and `expect_none` are asked from a `qb::test::Asker` -- the kit's driver is one; an
  actor of a test that expects itself derives from it instead of `qb::Actor` and, if it registers `qb::DownEvent`
  itself, hands the ones it does not expect to `Asker::on` -- and throw `std::logic_error` from any other actor, nothing
  sent, or for a type the probe does not record. An expectation ends with `cancelled_error` when the scope of the
  context it was asked in is cancelled (its waiter withdrawn from the probe) or when its asker is killed. It throws
  `qb::test::probe_gone_error` when no live probe holds the id, nothing sent, and when the probe ends meanwhile,
  however it ends: an `Asker` watches every probe it expects on, so a probe killed through a handle, or whose core
  stops on an error, ends the expectations on it too. That error comes two or three passes of the asker's core later,
  and only to an asker still there: one that stops with its engine is cancelled, never told its probe is gone. An
  expectation asked in an `onInit()` is not ended by that watch: it ends with the probe's answer, the asker's kill or
  the core's activation deadline (`qb::VirtualCore::activation_deadline_ns`, 5 s by default), which throws
  `cancelled_error` and removes the actor -- raise the deadline, or expect from a coroutine the `onInit()` spawns. The
  kit keeps a census of the probes of the process, one probe per id: a second probe at an id a live probe holds or a
  kit announced throws `std::logic_error` where it is added or built, and a kit holds its probes' ids until its
  `run()` returns, whether its engine started or not (until its destruction when it never runs). `TestProbe` refuses
  at compile time a type it could not record: an engine's default event but `qb::KillEvent` (a probe of
  `qb::SignalEvent` would take its engine's stop for itself, and `run()` would never return), one of the kit's own
  messages, a type named twice, a `const` or reference spelling. Header-only and additive; no test framework
  required. New guide `readme/6_guides/testing_actors.md`. Witnessed in `qb-core-test-system-testkit`, and the
  watchdog in `qb-core-test-system-delay-clock` (`DelayClock.ATestKitWatchdogWaitsOnTheMonotonicClock`,
  `ATestKitWatchdogOfDurationMaxWaitsForTheScenario` and the four `ATestKitRunOfNoWatchdogEndsWhen...` cases).

- **Varint-prefixed and netstring framing (Huly QB-80).** `qb/io/protocol/varint.h` brings the base-128 varint codec
  protobuf and MQTT share -- `varint::decode<Policy>` with five verdicts (`complete`, `incomplete`, `overlong`,
  `overflow`, `non_canonical`), `encode`, `encoded_size`, `encode_header` -- under two policies that are never
  confused: protobuf's (`varint::protobuf_policy`: ten bytes, any 64-bit value, an over-long encoding accepted) and
  MQTT's Variable Byte Integer (`varint::mqtt_policy`: four bytes, 268 435 455, the minimal encoding required). On
  it, `varint_prefixed` / `varint_binary<IO, Policy, LeadBytes, MaxPayload>` frame
  `[lead bytes][varint length][payload]` streams: one lead byte frames an MQTT control packet whole, its type and
  flags reaching the handler in `message::frame[0]`. `qb/io/protocol/netstring.h` brings Bernstein's netstrings,
  `netstring<IO, StringTrait, MaxDigits, MaxPayload>` and the zero-copy `netstring_view`. Both are inspection-only
  framers: they consume nothing and report the whole frame, so an empty payload -- an empty protobuf message, MQTT's
  `PINGREQ`, `0:,` -- is a frame of its header alone and is delivered, where `size_as_header` refuses a zero. Two
  bounds hold at the prefix, before a byte of the payload is waited for: the payload bound, by default the largest
  payload whose whole frame fits `QB_MAX_MESSAGE_SIZE` (`varint::default_max_payload<Policy, LeadBytes>()`; for a
  netstring the cap minus the digits, the colon and the comma), and the `max_message_size()` of the component's io base
  -- the cap it runs with, `set_max_message_size()` included -- which the io itself applies only once the whole frame is
  buffered. A netstring's length is refused at the digit that shows it is wrong, the colon not waited for, and its
  bound is also capped by what `MaxDigits` digits write. The decoded header is cached while the payload arrives; the
  bounds are checked at compile time against `size_t`, so no peer can wrap a frame size. `Header(n)` on both is the
  inverse of the decoder, for the sending side; it throws `std::length_error` past the bound. An MQTT control packet
  is framed by `varint_binary<IO, varint::mqtt_policy, 1>`; what an MQTT module still needs from the I/O component --
  a `DISCONNECT` queued before a protocol-error close -- is stated in the protocols guide. Witnessed in
  `qb-io-test-unit-varint-netstring-framing` and `qb-io-test-system-varint-netstring-roundtrip` (a loopback echo of
  each protocol); benchmarked beside `size_as_header` and `byte_terminated` in `qb-io-bench-framing-scanners`.

- **`channel<T>::waiter_census()` and `liveness()`: who is parked on a channel, and whether it still exists (Huly
  QB-273).** `[[nodiscard]] channel_waiter_census waiter_census() const noexcept` returns the parties parked on a
  channel right now, `{receivers, senders, selects}` -- the parked `recv()`, the parked `send()` and `send_for()`,
  the `select()` and `recv_for()` registrations --, at the cost of `size()`. An entry never outlives its waiter -- a
  timed wait that expired, a `select()` another channel won, a frame reclaimed while parked leave nothing (under
  Fixed) --, so it is the live population, not a history. One transient is counted: from a multi-channel
  `select()`'s resolution until its awaiter is destroyed, the channels that did not win still hold its resolved
  entry -- the rest of that turn for a `co_await select(...)`, longer for a named awaiter.
  `[[nodiscard]] std::shared_ptr<bool const> liveness() const noexcept` returns the channel's liveness token, `true`
  while the channel exists, which a `select()` copies before registering so that it can tell a channel it may
  retract from, from one it must not touch.

- **Coroutine suspension tracking cost instrument (Huly QB-248).** Four cells in
  `qb-io-bench-observability-overhead` (`BM_CoroTrackingOff`, `BM_CoroTrackingNamed`, `BM_CoroTrackingOn`,
  `BM_CoroTrackingDumped`) run the same 65536-step chain -- a root task awaits a child that yields once to the ready
  queue, so every step pays the root's task await (a transfer), the child's yield and the child frame's destruction,
  the three places an awaiter or a promise of qb tests the tracking gates -- with tracking off, with the root spawned
  under a name (the destructors' gate alone), with tracking on, and with tracking on plus the public `dump()` every
  64 steps. The first child takes the in-flight view through that dump after its yield, one dump per batch in every
  mode; count, checksum, dump count and the tracking flag complete the oracle, outside timing. Measured on an M4 Pro
  (Apple clang): 14.3 ns a step with everything off; a name on the thread costs 3.9 ns per child frame destruction
  (+27 %); tracking on costs 34.4 ns a step, 17.2 ns per recorded suspension with its erase (x3.4); 1024 dumps of one
  entry add 2.3 ns a step, about 150 ns a dump, within the spread of the tracking-on cell.

- **The HTTP request targets that are not URIs: `qb::io::uri::origin_form(target)` and
  `qb::io::uri::authority_form(target)` (Huly QB-1177).** `qb::io::uri` reads a URI reference (RFC 3986 §4.1), where
  a text that begins with `//` is a network-path reference -- `//evil.test/x` names the host `evil.test` and the path
  `/x` -- and `example.com:443` is the scheme `example.com` and the path `443`. An HTTP/1.1 request target in
  origin-form is an absolute path whose first segment may be empty (RFC 9112 §3.2.1), the request's authority its
  `Host` field; the target of a CONNECT request is in authority-form, a host and a port (§3.2.3). A server that read
  its targets as references let a client choose the host its handlers saw and the route they served.
  `origin_form()` reads the target as the constructor does with nothing in it read as an authority: the path keeps
  every byte (`///x` is `///x`), the query map is the same; `is_valid()` is false for a text that does not begin with
  `/` or holds a byte a request path may not hold (`is_request_path_character()`, next entry; the query and a fragment
  are read as the constructor reads them). `authority_form()` reads the host and the port, IP literals included, no
  scheme, the path `/`; `is_valid()` is false without a port or a host, with a userinfo, a second colon in a
  reg-name, a path, a query or a fragment, and the host's characters and the port's digits are judged as in a
  reference's authority (an IP literal is not checked to be an IPv6 address): a server checks the authority itself.
  `read_origin_form(target)`, `read_absolute_form(target)` and `read_authority_form(target)` give the same readings
  INTO an existing uri -- the text replaces `source()`, the components are parsed in place, no other uri being
  built -- and return `is_valid()`: they save a server a uri built apart and moved into its message, two moves of its
  strings and its query map (830 instructions a request on g++ 14, in qbm-http's HTTP/1.1 parse of a two-line GET).
  A copy or a move carries either reading, as for every uri. The six readings are `noexcept`: a query map that cannot
  be allocated leaves a uri that is not valid, and so does the copy of the text in the in-place readers, which return
  `false`; the factories take a text their caller copied, a by-value parameter whose copy throws in the caller. The
  reference parse is unchanged; the private `parse()` takes the reading as an enumeration, never a `bool`, so
  `uri::parse("...")` with a string literal still names the public factory.

- **A server reads `[`, `]` and `|` in a request path, as browsers send them: `qb::io::is_request_path_character()`
  and `qb::io::uri::absolute_form(target)` (Huly QB-1187).** RFC 3986 forbids those three octets in a path, and the
  WHATWG URL Standard's path percent-encode set leaves them as they are (§1.3), so a browser follows `/search/a|b` or
  `/doc/[1]` without encoding them; a URI reference refuses them, as in 3.3.0, and a server that read its targets as
  references refused such a request. `is_request_path_character(c)` is `is_path_character(c)` plus `[`, `]` and `|`,
  and the readings of a request target a server received -- `origin_form()`, the new `absolute_form()` and their
  in-place forms -- read their path with it. `absolute_form(target)` reads an HTTP/1.1 absolute-form target (RFC 9112
  §3.2.2), and the text an HTTP/2 or HTTP/3 server composes from `:scheme`, `:authority` and `:path`, as the
  constructor reads it but for that path; `is_valid()` is false without a scheme followed by `://`. No other octet is
  added: not `\`, which a browser turns into `/` in an http URL and Windows takes for a separator, nor `^`, which the
  standard percent-encodes since 2025, nor a space, a control, `"`, `<`, `>`, `` ` ``, `{`, `}` or a byte past 0x7F.
  A URI a client builds keeps its meaning: the constructor reads a URI reference, and `uri("http://h/a|b")` is
  invalid. `parse()` reads a path from a 256-entry table of the two sets, one lookup a byte, where it called the
  predicates.

- **`scripts/check-header-linkage.py` refuses a `thread_local` static data member read before its inline definition
  (THREAD-WRAP), and a `const` static data member defined out of class without `inline` (Huly QB-1246).** A
  `thread_local` static data member declared in its class and defined `inline` after it -- `listener::current`, whose
  type is its class -- may not be named in code between the class's opening brace and that definition: a member
  defined in the class body, a nested class, a template or a function written above it. On Darwin, clang gives the
  variable's thread wrapper the linkage of the declaration the translation unit's first reference names, so a
  reference from the class emits it strong, and two such units in one link are a duplicate symbol; Linux and the
  MSVC ABI never see it. A class template and an unevaluated operand (`sizeof`, `decltype`, `noexcept`, `alignof`)
  are not reported: their wrapper is never strong. `--min-thread-wraps N` refuses a run that paired fewer such
  members, and qb's `format-check` workflow passes `1`. The VAR-DEF rule now also refuses a class's static data
  member defined out of class `const` but not `inline` (`const int C::k = 5;`), which the 3.3.0 script passed:
  `const` gives internal linkage to a namespace variable only, and that definition is a strong external symbol.

- **`scripts/check-abi-macro-split.py` refuses every line a build-mode conditional compiles in a scanned header,
  unless the line that selects it carries a reason pinned to those lines by a digest (Huly QB-1284).** In 3.3.0 it
  matched four shapes anywhere in a conditional on `NDEBUG`, `_DEBUG` or `DEBUG` -- a type alias, a class's
  definition, an alignment or a packing, a line shaped like a data member --, and a text cannot tell a data member
  from a local variable, nor a function's body from a class's. It now reads no declaration, only lines, comments,
  literals and directives: each line of a branch of a conditional that names a build-mode macro or a macro derived
  from one -- the list, and where each comes from, is in the script's head, and every name under `_LIBCPP_`,
  `_GLIBCXX_` or `_MSVC_STL_` is one --, and each line outside such a branch that names one or the identifier `debug`
  (read as `qb::debug`), or on which the argument of `assert` writes (`++`, `--`, an assignment, `or_eq` too, but not
  under `sizeof` or another operator that evaluates nothing: it runs wherever NDEBUG is not defined), is refused unless
  the line that selects it -- for an `assert` read over several lines, its last -- ends with the comment the run prints,
  `// abi-lint: allow <digest> <reason>`, its reason written. The digest reads the lines, every character of their
  literals but a raw string's line splice, the directives of the build-mode conditional that select them, the header's
  path under its root and every `#define` and `#undef` of each name they hold, with the conditions it stands under and
  the definitions of the macros those conditions test, through every macro those definitions expand to, so that any
  change but a comment or a blank line beside blanks, or a run of blanks made longer or shorter, outside literals,
  refuses them again; it does not read which of those definitions is in force at the lines, nor say the reason is true.
  No reason answers, written on a governed line, a `return` of a value, a `#pragma`, an `#include`, a `#line` or
  `__COUNTER__` (one a macro's replacement holds is answered as any line is), nor a governed line that holds, whose
  macros reach or that a directive selects by, what CMake writes in a template (a `#cmakedefine`, a `@VAR@`): there the
  chain stops, and the line is refused. A header is refused whole where the script's reading and a compiler's are known
  to part -- its head lists these texts, and what it may misread without refusing --: not UTF-8, a line end other than a
  line feed or a carriage return before one, a backslash and blanks before a line end, a character outside comments and
  literals that is not ASCII, a header-name holding `/*`, `//`, a quote or a backslash or written behind a comment,
  `#embed`, `__has_embed` and `import` of a header unit, `/*` on a `#pragma`, `#error` or `#warning` line, a raw
  string's opener on a directive line, a literal followed by a raw string's prefix, a conditional's directive read as
  inside a comment or a literal, conditionals that do not balance, a header's template named otherwise than `.cmakein`;
  each refusal says what to rewrite. A header's suffix is read in any case, and the template CMake writes ev.h's
  configuration from, `src/qb/ev/config.h.cmakein`, is read as the text it is. One root is judged a run, where 3.3.0
  took several (`DIR [DIR...]` is now a usage error); `--context DIR` reads a directory's definitions without judging
  it, so that a module is judged with qb's and qb with no module's, and a run's last line says which contexts it read,
  or that it read none; `--units-to FILE` writes the pinned units for a list read with each change. The 3.3.0 annotation
  `// abi-lint: allow <reason>`, with no digest, is no longer accepted. On qb's `src` it pins 11 units: seven statements
  of functions' bodies in four headers and the two definitions of `qb::debug` in `qb/io.h`, annotated in comments alone,
  and two of libev's in `src/qb/ev/ev.h`, pinned in the script's own table. Three headers change with it:
  `qb/io/async/listener.h` lost the `#ifndef NDEBUG` that wrapped one `assert` and nothing else, the pre-C++11
  workaround that redefined `constexpr` in `qb/utility/build_macros.h` is gone, and the `#error` of
  `qb/io/tcp/ssl/openssl_required.h` names its directory in words. What the script does not see is listed in its head;
  what bounds it is the compiled check of `scripts/check-abi-layout-modes.py` (next entry), for the records it lays out,
  the macros it varies, on the host that runs it.

- **`qb-core-test-unit-abi-layout-modes`: the compiler checks that no build mode changes a layout of qb's (Huly
  QB-1284).** `NDEBUG`, `_DEBUG`, `DEBUG` and the optimizer's level are no part of qb's ABI fingerprint -- a consumer
  sets them from its own build type --, so no header may change a layout with them.
  `scripts/check-abi-layout-modes.py` compiles ONE translation unit of qb's headers -- every header of `src/qb`, the
  five umbrellas first, less the event loop's C headers, the vendored libraries' headers and those of a capability
  the build lacks -- with `qb-core`'s own flags in seven modes: `-DNDEBUG -O2`, `-O0`, `-DNDEBUG -Os`, `-D_DEBUG`,
  `-DDEBUG` and both at `-O0`, and `-O2` without `NDEBUG`. clang lays out every complete record
  (`-fdump-record-layouts-complete`), and the run fails on a record present in every mode whose layout differs,
  whoever owns it -- qb's, the vendored `uuids`, `nanolog` and `ska`, the standard library's, a local class or a
  closure --, and on a record or a specialization of `qb`, `nanolog`, `ska` or `uuids` that only some modes hold. A
  second compile probes every member whose type may be an enumeration for its underlying type, its size and its
  signedness, which a layout does not show where the next member's alignment absorbs a width. A template's body has
  no layout until a record is made from it: `tests/core/unit/build-contracts/abi-layout/instantiations.h` makes them
  with stub arguments, and a census of clang's AST fails on a body of the tree's headers that declares a data member,
  a base, a virtual function or an alignment and is laid out in no mode it is defined in, unless `not-laid-out.txt`
  lists it with its reason, held by its header, its qualified name and the digest of its lines. Every class template
  and alias template with a default template argument is listed in `default-arguments.txt` with its use, and the run
  fails where what that use names differs between modes. A planted fixture and a canary prove the script's readings
  on every run, on the compiler that runs it. `floors.txt` holds the measured floors, one row a configuration (the
  standard, SSL, compression, logging, the jthread and the `expected` qb uses), which
  `scripts/abi-layout-floors.py --work <an empty directory>` measures over the sixteen configurations and prints; a
  configuration with no row is not checked, said in the entry's output (`ctest -V`), and fails the entry where qb's
  option `QB_ABI_LAYOUT_REQUIRE_FLOORS` is ON -- OFF by default, so a packager's or a consumer's build gets no red
  test for a figure nobody measured; qb's clang CI rows turn it ON, and the `cmake` workflow's `abi-layout-floors`
  job measures the sixteen on Linux and holds the file to them. A floor is a lower bound. It does not see a vtable, a
  width a template argument selects in a specialization no unit lays out, an enumeration held only through a
  pointer, a reference or a heap container, nor an enumerator's value: the script's docstring lists what it does not
  see, and `scripts/check-abi-macro-split.py` stays the early warning. `qb_add_abi_layout_test()`
  (`cmake/qbAbiLayout.cmake`) registers the compare and eight entries of the script's self-test (`-refusals-1-of-8` to
  `-8-of-8`), and is the hook a qbm module calls for its own headers; the entries skip, saying why, under GCC, under
  MSVC and on the Microsoft ABI, and so does a compare whose census Apple clang 21's AST dumper crashes on. The
  figures `floors.txt` holds are measures of this tree, made with Ubuntu clang 22.1.8, a row for each of the sixteen
  configurations: how many records of the project's namespaces are compared in every mode, and how many template bodies
  laid out. A run that compares or lays out fewer than the row of its configuration fails.

- **`qb_add_build_contract()` (`cmake/qbBuildContract.cmake`): a compile-time refusal held by a ctest entry (Huly
  QB-1248).** `qb_add_build_contract()` -- `MODULE`, `NAME`, `SOURCE`, `LINK`, `MESSAGE` (a regular expression),
  `CONTROL_DEFINITION` and optional `LABELS` -- registers an entry, `<module>-test-unit-<name>`, that builds, on
  demand, a unit that must not compile, and passes when the build fails with one error, the `static_assert`'s message
  (`cmake/check_build_contract.cmake`, run with `cmake -P`): a unit that compiles, or one refused for another reason
  too, fails it. The output is read with its terminal colours removed, and the nested build runs under `LANGUAGE=C`,
  so that GCC's diagnostics are read in English; an output whose severity the verdict cannot read fails, with the
  lines it printed. The same unit, the control definition set, is the target of the entry's name: built and linked
  with the suite, so that the contract's unit is otherwise sound, compiled without coverage instrumentation, and
  listed in the global property `QB_BUILD_CONTRACT_TARGETS`, which the coverage targets build -- never in
  `QB_TEST_TARGETS`. qb-io's two contracts hold `io_handler::extractSession()`'s refusals of a member
  `inactivity_timer_t` that names a timer it cannot use (under Changed). The verdict itself is held by
  `qb-io-test-unit-build-contract-verdict`, which judges planted outputs, nothing compiled: it fails when the verdict
  refuses the one error -- in GCC's form, coloured or not, MSVC's, beside a note and a source excerpt -- or accepts a
  unit that builds, a second error, another reason, a failure that printed no error line, a warning, or a severity
  word in a language it does not read.

- **A QUIC connection's close tells the peer's close as it was sent, and what its code is a code of (Huly QB-1284).**
  3.3.0 told a connection its peer closed with error code 0 and "QUIC connection close received", whatever the peer
  sent, and a transport close as `application_close`. `event::connection_closed` now tells an application close
  `application_close` with the peer's application error code; a TLS alert -- a transport close in CRYPTO_ERROR's
  range, RFC 9001 section 4.8 -- `handshake_failed` with the code the peer sent, CRYPTO_ERROR plus the alert (0x178
  for `no_application_protocol`); any other transport close `transport_error` with its QUIC transport error code,
  NO_ERROR (0) included; and `reason_phrase` the reason the peer sent when it is text, else "QUIC connection close
  received": text is UTF-8 (RFC 9000 section 19.19) with no control character (C0, DEL, C1), at most the 1024 bytes
  ngtcp2 keeps of a longer reason, a character that bound cuts left out. A number alone cannot say whose it is --
  `transport_error` is also told for this side's own transport close (under Changed) and for a system error of this
  side's socket (the loop's kill: ENOMEM, 12, the number of a peer's APPLICATION_ERROR) --, so the close carries
  `code_space`, a `qb::io::quic::close_code_space` appended to `event::connection_closed` and `backend_event` (default
  `none`): `peer_transport` and `peer_application` -- the two CONNECTION_CLOSE frames' spaces, RFC 9000 section
  19.19 --, `local_transport` and `local_application` -- the same two of the CONNECTION_CLOSE this side wrote --,
  `system`, and `none`: no space told, a code 0 -- none exchanged: an idle timeout, a close no frame carried -- or a
  number only its teller can read (a custom backend that sets no space; a class's own `fail_transport()`, whose new
  defaulted parameter tells one). A `std::error_code` could not carry the space: a QUIC code is 62 bits.
  `event::connection_closed` and `backend_event` each grow by 8 bytes against 3.3.0, one-byte members placed after
  their last 8-byte one (`backend_event` with `one_half` and `direction`, also new in 3.4.0): 48 to 56 and 88 to 96
  bytes with libc++ (arm64), 56 to 64 and 96 to 104 with libstdc++'s 32-byte `std::string`. Witnessed in
  `qb-io-test-system-quic-handshake` (`AReceivedCloseIsToldWithTheSpaceOfItsCode`, the space asserted where each
  other close is told), in `qb-io-test-system-quic-native-alloc-failure` and in `qb-io-test-unit-quic-adapter`
  (`AKillsErrorAndAPeersTransportCodeOfTheSameNumberAreToldApart`, `EveryCloseOfTheEndpointTellsTheSpaceOfItsCode`).

- **A QUIC peer's STOP_SENDING is told when it is received (Huly QB-1284).** 3.3.0 set ngtcp2's `stream_stop_sending` --
  its notice that THIS side stopped reading -- and not the callback of the peer's frame: an endpoint learnt that its
  peer asked it to stop sending on a stream only when the stream closed, and kept producing data nobody would read until
  then. `event::peer_stop_sending { connection_id; id; error_code; }` tells it at its receipt, with the frame's code,
  once per stream, never after the connection's close (`backend_event::kind::peer_stop_sending`; the endpoint's
  `dispatch(event::peer_stop_sending const &)`, default nothing; the facades forward it to an `on()` written for it --
  an `on()` that is a template taking any event is not told this one, which 3.3.0 did not have).
  Nothing of the stream ends there: it stays open, its session registered, the peer's data still arrives on a
  bidirectional stream; what this side sends on the stream from then on is dropped for that stream alone, the connection
  untouched; and the stream's whole close is told as before (`stream_closed`, `reset`, the stop's code). A backend says
  whether it tells it: `backend::tells_received_stop_sending()` (public, not virtual; a backend answers through the
  protected hook `do_tells_received_stop_sending(backend_hook)`, default `false`) -- the native backend does
  when qb is built against the headers of ngtcp2 1.24.0 or later, whose `recv_stop_sending` it then sets; built against
  older headers, the stop is known only at the close. The headers decide it, not the library a program loads, which must
  be of those headers' minor release or a later one within their major (an installed qb holds a consumer to it). A
  custom backend rebuilds for the extended vtable. Witnessed in `qb-io-test-system-quic-handshake`
  (`APeersStopSendingIsToldAtItsReceiptOnceAndTheStreamGoesOn`: each side opening, a bidirectional and a unidirectional
  stream, `peer_stop_sending` 0x77 at the receipt and no close, 5 x 4000 bytes sent after it reaching nothing, the
  connection intact, never told again; `OnAStreamThePeerStoppedWhatThePeerSendsStillArrives`) and in
  `qb-io-test-unit-quic-adapter` (`APeersStopSendingReachesTheProgramAndTheStreamsSessionGoesOnReading`).
- **`listener::is_draining_deferred()` says whether a deferred callback is on the stack (Huly QB-1283).** A read-only
  query, owner thread only: true while a callback `defer()` queued runs -- drained at the tail of a `run()`, by the
  drain a blocking run makes inside the loop, or in a turn such a callback opens by running the loop --, false in the
  program's own code, in a watcher's handler and in a coroutine the scheduler drains, and on `listener::current` after
  its destructor. The drain at a run's tail runs after libev's run has returned and before the coroutines: the loop's
  depth and `CoroutineScheduler::is_draining_ready()` do not see it, and `total_events_processed()` is raised after it.
  With the three, a library tells code the loop runs from the program's own call: qbm-pgsql's `await()` reports the
  failure of the program's own call it is chained on and leaves one written by a deferred callback to that callback's
  caller. Nothing else reads it; no member, layout or count changes. Case: `qb-io-test-unit-listener-defer-nested`,
  `IsDrainingDeferredSaysWhetherADeferredCallbackIsOnTheStack` (the tail of a non-blocking run, a blocking run, a
  handler a callback's pump runs, against a watcher's handler, a coroutine and the program's own code).

- **`Actor::is_actor_alive_or_activating(id)` says whether an actor of this core hears what is sent to it, now or once
  its `onInit()` completes (Huly QB-1284).** `is_actor_alive(id)` is false for an actor whose `onInit()` still awaits,
  so a registry of ids pruned with it drops an actor that registered itself in its `onInit()`. The new member is true
  from an actor's constructor to its death -- of itself too, there and in its `onInit()`, whether it was added before
  the engine started or at run time -- and false once the actor is killed or its activation has failed, and for an id
  of another core. A service's logical address asks its current incarnation. `qb::PubSub` prunes with it.

- **`qb::dedup_reply_dies_quietly<Reply>` lets a `qb::dedup_map` drop a reply where it stands (Huly QB-1284).** A value
  now dies with the map whole, so that its destructor may call `find()` or `put()` (see Fixed), which costs a replacement
  and a `clear()` a few moves a reply that does neither has no use for. The variable template is `true` for a trivially
  copyable reply, for the standard strings and for vectors of such replies, with the standard allocator: for them a map
  costs what it did in 3.3.0, or less, with nothing to write. A program specialises it to `true` for its own aggregate
  of those; one that does not pays 38 instructions a replacement (g++ 14 and clang 22, arm64). Benchmark:
  `qb-core-bench-dedup-map`, one aggregate that says it and one that does not.

- **`qb::allocator::base_pipe<T>::take_back(size, place)`: a growth the system refuses is an answer (Huly QB-1284).**
  `allocate_back(size)` for a caller that cannot throw: `true` and the place, or `false`, `place` null and the pipe as it
  was. It asks for no memory, and costs what `allocate_back()` does, where the pipe has the room.
  `take_back_from(size, source, place)` is the same for a copy whose source may lie in the pipe, as
  `allocate_back_from()` is.

### Changed

- **With `QB_STDOUT_LOGGING`, a critical line goes to the error stream (Huly QB-1284).** `QB_LOG_CRIT` wrote it to the
  standard output, as every other level: a program that collects its error stream alone never saw a refused connection
  of qbm-pgsql or a dropped link of qbm-redis, while qbm-http's critical lines were there. The four other levels, the
  logger of `QB_WITH_LOGGING` and a build without either are as they were.

- **A disabled `with_timeout` reads zero (Huly QB-1284).** After `setTimeout(-1s)`, or built with it, the timer was
  stopped and `getTimeout()` answered minus one second, where its documentation says zero.

- **The functions of `qb::crypto` that return a string are no longer `noexcept` (Huly QB-1284).** `base64::encode()` and
  `decode()`, `to_hex_string()`, `hex_to_string()`, `evp()`, `md5()`, `sha1()`, `sha256()`, `sha512()` and `pbkdf2()` ask for
  the memory of what they return. Refused, the program ended; `std::bad_alloc` now reaches the caller, and so does what a
  stream read by a digest throws when it was told to (`std::ios::exceptions()`). An empty string still means what it meant.
- **A token there is no memory to judge is not refused (Huly QB-1284).** `jwt::verify()`, `crypto::verify_token()` and
  `crypto::decrypt_with_metadata()` answered a refused allocation as they answer a forged token: `INVALID_FORMAT`, an empty
  payload, no value. They throw `std::bad_alloc` now, as `verify_password()` throws for a password it could not judge, and
  `encrypt_with_metadata()` throws it as it is, no longer as a `std::runtime_error`.
- **What a TLS session or an engine builder hands back is no longer `noexcept` (Huly QB-1284).**
  `ssl::socket::get_peer_certificate_details()`, `get_peer_certificate_chain()`, `tls_server_end_point()`,
  `get_negotiated_cipher_suite()`, `get_negotiated_tls_version()`, `get_alpn_selected_protocol()` and
  `get_last_ssl_error_string()` ask for the memory of their answer, `ActorBuilder::idList()` for its list,
  `ssl::Context::adopt()`, `ssl::Context::share()` and `ssl::listener::init(SSL_CTX *)` for what holds the context,
  `async::tcp::acceptor`'s constructor for its protocol. Refused, the program ended, in 3.3.0 too; `std::bad_alloc` now
  reaches the caller, never an empty answer, which says that there is nothing to hand back. `adopt()` and `init()` free the
  `SSL_CTX` they were handed, `share()` leaves the caller's reference as it was.
- **`CoroutineScheduler()` and `awaiter_base::register_suspended()` are no longer `noexcept` (Huly QB-1292).** Each asks for
  memory: the first for the places its coroutines are woken from, the second for the record of a coroutine that waits.
  Refused, the program ended; `std::bad_alloc` now reaches who builds the scheduler, or the `co_await` of an awaiter of the
  program. An `await_suspend` that is itself `noexcept` and calls `register_suspended()` still ends the program when it is
  refused: leave `noexcept` out.
- **A `with_timeout` timer armed again by hand reads the clock once for one activity (Huly QB-1284).** A fire reads
  the loop's clock to measure the time left since the activity recorded (`updateTimeout()`, `setTimeout()`). A fire
  that finds that activity's timeout behind it now clears the activity before it calls the handler: the clock only
  grows and the timeout changes only with a new activity, so every later fire is the timeout too, and reads no clock
  until an activity is recorded again. A timer its handler arms again by hand read the clock at every fire for an
  activity recorded once, which 3.3.0 did not. No fire calls its handler at another time than before. Instructions
  for such a fire and its re-arming, 3.3.0 then now: 669 then 647 with g++ 14, 641 then 625 with clang 19.

- **A non-blocking pass of the event loop on io_uring costs less than in 3.3.0 (Huly QB-1284).** With
  `QB_EV_BACKEND=iouring`, the loop makes its non-blocking pass -- what a core that polls every pass runs -- and its
  blocking pass in two functions: the non-blocking one submits what is pending, drains what completed and asks for what
  the kernel holds back, and carries nothing of the deadline a blocking pass waits for (under Fixed: the two io_uring
  entries of Huly QB-1283, which had put that on every pass). Over a quiet ring it calls nothing. Instructions per
  `listener::run(EVRUN_NOWAIT)`, 3.3.0 then now, g++ 14 on x86-64, counted with callgrind: one quiet descriptor 344
  then 313; one ready descriptor 650 then 643; eight ready 2435 then 2393; a timer due beside a quiet descriptor 490
  then 454. No allocation in any of them, as in 3.3.0. The epoll passes are the next entry's. The loop's own cases are
  in qev's suite.

- **The epoll pass reads the events of a wait through a pointer (Huly QB-1284).** The events were read by index from
  the loop's own array: clang 19 read the array's address again and scaled the index at every event, and the loop's
  pass over eight ready descriptors cost it five instructions more than 3.3.0's (1143 against 1138, the loop alone).
  The address is read once and a pointer walks the events, entered only when the wait gave some: with clang 19 that
  pass now costs 21 instructions fewer than 3.3.0's.
  Instructions per `listener::run(EVRUN_NOWAIT)`, 3.3.0 then now, g++ 14 on x86-64, counted with callgrind: one quiet
  descriptor 400 then 399; one ready descriptor 541 then 533; eight ready 1472 then 1415; a timer due beside a quiet
  descriptor 546 then 540; eight timers due 1943 then 1902. No allocation in any of them.

- **QUIC reads and flow-control credits share a deadline sample with the next write (Huly QB-1284).**
  When a read or a credit already requires a write, the listener can wait for that write to sample the deadline.
  An earlier timer pass or `next_timeout()` query refreshes just the pending connections. The drain still attempts
  the write even when a previous send has already queued packets.

- **A callback `connect()` owns the completion it will call, or does not compile (Huly QB-1284).** The six callback
  connects of `qb/io/async/tcp/connector.h` -- `async::tcp::connect<Socket>()` in four forms,
  `starttls_connect<Socket, Negotiator>()` in two -- kept a callable given by its name as a reference, in 3.3.0 too:
  `auto cb = ...; connect<Socket>(uri, cb);`, the scope of `cb` ends, and the completion called a dead object. They own
  it now, by the rule of a new header, `qb/utility/owned_callable.h`: a temporary, or a callable handed over with
  `std::move`, is moved in as before, a name is copied, and `std::ref(cb)` shares the caller's object. The copy is called
  as the name was given: a `const` one as const.
  - **Behaviour change: a name whose copy may not be the same callable does not compile**, and the error says what to
    write. `std::move(cb)` hands it over, or `std::ref(cb)` shares it, for a class that does not copy, a `mutable` lambda
    with a capture, another class with a state whose call operator is not const, and a `std::function`. `std::ref(cb)`
    shares it, and nothing else does, for a polymorphic class that is not `final`, a CRTP base and a class that shares
    itself (`std::enable_shared_from_this`): `std::move` would take the base alone, or an object without an owner. An
    object shared with `std::ref` stays alive until the answer, as 3.3.0 asked of every name.
  - What the compiler cannot see is copied, as `std::thread` copies it, and `std::ref(cb)` is then what the name alone
    was in 3.3.0. It is: a class written by hand with a `mutable` member, or with two call operators, const and not; an
    object that holds a `std::function`, or such an object -- in a lambda's capture, a member, one base of several, a
    `std::bind_front` --; a lambda that takes itself, `[n = 0](this auto &&self, ...) -> void`; a class that shares
    itself, but by a private base or by two such bases; and a base of the object outside the CRTP forms the header reads:
    a template that mixes types, values and templates in another order, or, with Clang, takes a reference as a value or a
    value of a type another argument names, a class that is no template between the two, a derived class that is made by a
    template, declared in a function whose name holds a `<`, or incomplete where the connect is instantiated. And a copy
    does not see what the program changes in its own object after the connect.
  - No class is made to be asked, with one exception, with Clang: an argument of the completion's own class whose template
    gives it another name (`[[clang::preferred_name]]`) and takes its arguments in an order the header does not read is
    completed by the connect.

  Witnessed in `qb-io-test-unit-owned-callable`, the six build contracts beside it, and
  `qb-io-test-system-connect-callable`.

- **A value's destructor may reach its flat table (Huly QB-1284).** `clear()`, the destructor and an assignment of
  `qb::unordered_flat_map` or `qb::unordered_flat_set`, and `erase(begin(), end())`, take every value out of the table
  at once, before the first of them dies: their destructors find the table empty and whole, and may search and walk
  it, insert -- what is inserted during `clear()` stays, during the destructor or an assignment it dies in a further
  turn --, reserve, `clear()` again, swap, move or assign it, not end it. The values die in 3.3.0's order and the
  slots are kept. `erase()` moves the value out of its slot and lets it die last: its destructor finds the table
  without it and with the others, and may change it, the position returned being valid only when it did not. The erase
  of a part of the table takes the whole part out before the first of its values dies, in 3.3.0's order: their
  destructors find the others, and must not change the table there: the range is slots. A value whose move or whose
  destructor may throw dies in its slot in an erase, and must not reach the table there; one whose move leaves its
  destructor something to do -- a type with a destructor and no move constructor is copied -- must not change it
  there. In 3.3.0 such a destructor found its own value half destroyed in a slot still counted, and an insertion, a
  second `clear()`, a swap or a reserve freed or moved the slots under the walk. A destructor that throws leaves the
  table whole, with the values `clear()` had not reached. The cost, against 3.3.0 and for values whose destructor may
  run code of the program's: 15 to 37 instructions for a `clear()` or an assignment, whatever the number of values,
  and 11 to 20 for the end of a table of one -- the end of 1 000 values costs about one a value fewer --; at most one
  a value in `erase()`; in the erase of a part of the table, 8 to 13 a value for a hundred or more, 18 to 160 for a
  part of one and 100 to 640 for one of ten.

- **A value leaves its hash table just before it dies (Huly QB-1284).** Whenever a value's destructor runs, `size()`
  is what a walk of the table visits and what `find()` finds, and the value that dies is not among them. While
  `clear()`, the destructor or an assignment of `qb::unordered_map` or `qb::unordered_set` destroys the values, the
  table still holds the entries not reached; `qb::unordered_flat_map` and `qb::unordered_flat_set`, below, hold none.
  In the node tables an entry is unlinked and counted out before its value's destructor runs, and the table holds the
  others: that destructor may search and walk the table, read its size, erase another entry by its key or by a
  position it holds, insert, reserve, `clear()` again, swap, move or assign the table -- and end it, during `clear()`
  only. A range erase takes its whole range out before the first of its values dies, and their destructors may do the
  same there, short of ending the table. In `clear()`, an insertion, a reserve or a rehash parts the table from the
  entries still to die, which die in `clear()`: `find()` no longer sees them, and a position held to one of them is no
  longer valid, as after any rehash. What is inserted during the destructor or an assignment dies there too: a value
  whose destructor always puts its own key back never lets them finish. 3.3.0 destroyed each value in an entry still
  linked and counted, and freed under its walk what an insertion, a second `clear()` or the table's end let go. The
  cost, in instructions counted on x86-64 with g++ 14 and clang 19 against 3.3.0, is paid by tables whose values have
  a destructor that may run code of the program's, and buys a `size()`, a `find()` and an `erase()` that are right
  inside every such destructor: with g++ about half an instruction an entry in `clear()` and in the destruction of
  1 000 entries (the count is kept an entry at a time), with clang none; 3 to 5 for a `clear()` of one entry and up to
  7 for the destruction of a table of one, 3 to 16 for a move assignment onto a table of one, 2 or 3 on a move
  construction and on a swap (a value's destructor can move or swap the table from inside its own `clear()`). A table
  filled and dropped in one function costs less than in 3.3.0 at every count from 1 to 1 000: 56 to 201 fewer for one
  entry. So does `erase(begin(), end())` of 1 000 such entries, by 7 to 9 %; the erase of a range of one costs 5 to 9
  more. A number, a `std::string` with its own allocator and a pair of such run nobody's code when they die: their
  tables pay none of this; what is left there is g++ 14's choice of registers, 2 to 4 % on the erase of 1 000 of them
  one by one and 1 to 3 % on a rehash. An insertion that grows the table searches for its key once, where 3.3.0 did
  twice, and `try_emplace()` hashes it once: a hash or a comparison that counts its calls sees fewer. A `clear()` of
  an emptied table returns at once.

- **A call of `qb::crypto` or `qb::jwt` that OpenSSL refuses with a reason leaves the thread's OpenSSL error queue
  empty (Huly QB-1284).** A refusal for which OpenSSL queued nothing leaves the queue as it was; one for which it
  queued something leaves it empty. In 3.3.0 a refusal that throws took the queue's oldest entry off and left the
  rest; a refusal told by value -- a signature that does not verify, `pbkdf2()`'s empty key -- touched nothing, and
  OpenSSL's entries for it stayed on the thread above the program's. Where OpenSSL queued its reason, the entries
  another call had left in the queue before -- the program's own, another library's, a failed TLS call's -- now go
  with the call's own, their marks too, and the oldest of them is the one a failure names, as in 3.3.0: a program
  reads its own entries before it calls `qb::crypto`. Where OpenSSL queues nothing -- an AEAD tag that does not verify
  (`decrypt()`, `verify_token()`, `decrypt_with_metadata()`, `ecies_decrypt()`), an ECDSA signature that is not DER
  (`ec_verify()`); read on OpenSSL 3.5.7, 3.6.3 and 4.0.3 -- no call is made into the queue, which is as it was, as
  in 3.3.0; a build against OpenSSL 4 looks at the queue's newest entry for the one OpenSSL 4.1 queues for a refused
  tag, and takes that entry alone away. A call that succeeds touches nothing (see Fixed).

- **A digest OpenSSL refuses is an empty string, for `md5()`, `sha1()`, `sha256()` and `sha512()` of a string as of a
  stream (Huly QB-1284).** An empty string means the digest was not computed: a program that compares two digests
  must refuse the empty one. The stream forms answered so already. The string forms ignored OpenSSL's answer and
  returned the hash as it stood: zero-filled when the first digest was refused -- the same 20, 32 or 64 octets for
  every input, on a host whose provider does not serve the digest or under a refused allocation --, the digest of
  the iteration before when a later one was. A refusal at any iteration now answers the empty string, never the
  digest of the iteration before it. `md5()` of a string has nothing to be refused today (its one-shot is OpenSSL's
  own MD5), and follows the same rule. A stream is digested 128 KiB at a time, and OpenSSL's answer for each part
  was never read: a part refused -- a provider in its error state --, the parts after it served, `evp()` and the
  stream forms returned the digest of an input short of that part. They now answer the empty string.

- **`qb::io::socket::is_open()` and `native_handle()` are compiled where they are called.** Each is one read, and was a
  call into the library: with g++ a TCP connect, its accept and the two closes make 24 fewer instructions. The
  signatures are the same.
- **A program this process launches is not given the sockets qb opened, nor the files of `sys::file` (Huly QB-1284).**
  In 3.3.0 it was given each of them on Linux and macOS, and on Windows each socket when it was launched to inherit
  handles. A child still running then kept, once its parent was gone, the listening port -- the server started again
  got EADDRINUSE -- and the connections, whose peers did not see the end; on Windows it kept the port of a listener
  the parent had closed, too. `socket::open()`, `open_ex()`, `accept()` and `accept_n()`, which every TCP, TLS, UDP,
  QUIC and Unix socket of qb comes from, and `sys::file::open(path)` now ask the system to close it at the launch: on
  Linux and the BSDs in the call that opens, at no call more; on Windows in the call that opens, and by one
  `SetHandleInformation()` for a socket it accepts; on macOS, which has no such flag for a socket, by one `fcntl()`
  after it. What the program opened and gave to qb stays as it is, and a `fork()` that launches nothing changes
  nothing. A program that hands a socket to its child on purpose says so before the launch: `fcntl(s.native_handle(),
  F_SETFD, 0)`, or on Windows `SetHandleInformation(reinterpret_cast<HANDLE>(s.native_handle()), HANDLE_FLAG_INHERIT,
  HANDLE_FLAG_INHERIT)`; one it puts at another number with `dup2()`, the child's standard input for instance, needs
  nothing.
- **`endpoint::operator bool` is false for a Unix path too long for an address (Huly QB-1284).** It was true in 3.3.0,
  of an endpoint whose path `as_un()` had cut, and which named another socket. A program that tests the endpoint before
  it uses it now takes its refusal there, before any call; `endpoint::path_too_long()` tells it from an empty one (under
  Fixed).
- **What qb does with a session, a client, a server or a file it asks of the program's class, as in 3.3.0, and a class
  that takes a name qb must answer itself is refused (Huly QB-1284).** A class that wraps one of qb's operations by a
  member of its name has it called, wherever 3.3.0's call compiles on it; a member of that name with another purpose --
  a data member, other arguments, alone or beside qb's own member that a `using` brings in -- is the program's own.
  Asked: `write()`, `read()`, `flush()`, `eof()`, `in()`, `max_write_buffer_size()` (once an operand),
  `has_reset_on_pending_read`, `shared()` (held beside the server's reference), a file's `close()` and `do_read`, the
  `id()`, `start()` and `disconnect()` of a server's session, and a QUIC session's `flush()`, `max_write_buffer_size()`
  and `shared()`. `pendingWrite()` and `out()` are asked with a `write()` of the class's, `pendingRead()` with a `read()`.
  Refused at compile time, by name: one of those three alone (rename it, or provide `write()`, or `read()`, with it); a
  QUIC session's `id()`, `connection_id()`, `pendingWrite()`, `out()`, `pendingRead()`, `append()`, `process()` and
  `dispose()` (rename it, and count in a handler or in the protocol); a `has_server` of another value than qb's base
  gives (rename it, and tell a server of its own in `on(event::disconnected&&)`).
  `transport()`, `server()`, `cancel_linger()`, `transport_io_type` and `base_io_t` are qb's base's, whatever the class
  declares: a program relays its transport by the `Transport` argument of `tcp::client`.
  A component base that is private or protected is found as a public one is, through a friend the base itself
  declares: no base has to be made public for qb to select it, nor any friendship granted to an internal class.

- **`qb::PubSub::subscribe()` returns whether the subscriber hears the next publication (Huly QB-1284).** It returned
  `void`, and took any id. It now returns `true` when publications reach the subscriber, now or once its `onInit()`
  completes, and `false`, nothing added, for what they cannot reach: an id of another core, a broadcast or an invalid
  one, an actor that is dead, killed or whose activation has failed. In 3.3.0 an id of another core was added, and heard
  what was published until the next subscribe, or the 1 024th publication, dropped it: add a bus on that core.
  A pointer to member typed `void (qb::PubSub<E>::*)(qb::ActorId)`, written for 3.3.0, no longer takes its address: type
  it `bool`.

- **A `qb::PubSub` finds a subscriber by its id, and sweeps the dead less often (Huly QB-1284).** In 3.3.0 each
  `subscribe()` asked every subscriber whether it was alive and compared them all with the new one, and each
  `unsubscribe()` walked them all. Both are now one lookup, whatever the number of subscribers. The dead are swept by a
  `subscribe()` that finds the list doubled since the last sweep, and by every 1 024th publication as before: a
  subscriber that dies without `unsubscribe()` may stay longer, the list holding at most twice what the last sweep kept
  plus one, and each publication meanwhile is one `not_found` dead letter for it. `subscriber_count()` leaves it out;
  `unsubscribe()` before dying leaves nothing behind. A publication reaches the subscribers in the order they
  subscribed, as before.

- **A core's pass pays for the actors whose `onInit()` awaits now, not for the most it ever had (Huly QB-1284).** In
  3.3.0 the pass walked every slot of the table that holds them, a table that never gives one back: a core that had
  4 096 at once paid for them at each later pass with one in flight. It now walks those in flight alone, in the order
  their `onInit()` suspended, and completes them in that order (3.3.0: the table's). Instructions a pass, one tick
  callback included, here against 3.3.0 (g++ 14, arm64): 882 against 1 147 with one in flight, 1 698 against 4 206 with
  64, 965 against 14 144 with one after a burst of 4 096; with none, 318 against 401.

- **What an actor does most often costs less (Huly QB-1284).** Instructions here against 3.3.0, g++ 14 on Linux arm64
  unless said:
  - An event pushed to an actor of the same core and received: 101 against 104, 256 of them a pass.
  - An event broadcast to a core, sixteen of its actors hearing it: 186 an actor against 205.
  - `defer()` and the turn that runs what it queued: 215 against 231 for one callable, 24 816 against 29 821 for 256.
    Turns that defer up to 31 callables allocate nothing (3.3.0: a block for each sixteen): a callable stays where it
    was put, runs there and dies there.
  - `sleep()`: 1 001 against 1 139. `cancellable_sleep()`: 1 631 against 3 045, and 32 020 against 52 526 when it is
    cancelled. It is one coroutine, with no allocation of its own (3.3.0: two), and no longer spawns one for its timer.
    A cancelled one still throws `cancelled_error` where it is awaited.
  - A registration with the loop and its end, what an io object or a timer pays: 94 against 103.
  - `watch()` and its `unwatch()`: 1 163 against 1 715 for the only watcher of an actor, 837 against 1 184 among eight,
    1 200 against 2 207 among 128; two allocations against four for the only one. Past 32, what a watch reads no longer
    grows with the number of the actor's other watchers.
  - An `ask()` with a timeout and its reply on one core: 1 298 against 1 334; with 1 000 others waiting, 1 379 against
    6 360.
  - A coroutine spawned that ends at once: 735 against 840. `when_all()` of two that wait: 4 263 against 4 643,
    `when_any()` of two: 4 322 against 4 584.
  - An actor created and destroyed: 857 against 876 (macOS arm64).

- **Three members that no document named are not what they were (Huly QB-1284).**
  `task<void>::promise_type::scheduler_`, which a program reaches through a coroutine handle, no longer holds a
  pointer: read, it converts to the scheduler that resumes the coroutine, as before; a program that assigns it, or
  deduces its type (`auto *s = promise.scheduler_`), no longer compiles: write `CoroutineScheduler *s`.
  `cancellable_sleep_awaiter::state` and its type `sleep_state` are gone with the coroutine they were shared with.

- **TCP resumes a suspended read through the ordinary framing loop (Huly QB-1284).** The client consumes retained
  bytes before reading the socket again. A successful write advances the queue cursor once and a full drain resets
  the buffer. With no end-of-stream handler, the dispatch restores readability as its last operation, after checking
  whether the loop stopped the watcher. The bundled event loop keeps change-list allocation out of the usual watcher
  update path.

- **A message that ends with a delimiter is framed by blocks of octets, no longer one octet at a time (Huly
  QB-1284).** `qb::protocol::base::byte_terminated`, under the text, command and NUL-terminated JSON protocols,
  compares sixteen octets at a time with the vectors every x86-64 and arm64 processor has, and leaves a long read to
  the C library's `memchr` -- past 64 octets on x86-64, past 4 KiB on arm64, where glibc and macOS compare no wider.
  The first octets are read one by one where a predicted branch is cheaper than a compare: in a read of up to 64
  octets, and on arm64 in any read. A read of more than 64 octets on x86-64 may be one long message or many short
  ones: one compare of sixteen comes first, and the library is called only when it finds nothing. Another architecture
  compares eight at a time with integer arithmetic, and so does cl for arm64. The answers are those of 3.3.0, whatever
  the delimiter; no octet past the input is read; after a short read the search resumes where it stopped; an input
  that is no `qb::allocator::pipe<char>` is read octet by octet, as in 3.3.0. Instructions of the framing alone, a
  message, when a read holds 64 of them, 3.3.0 / now, g++ 14 on x86-64: 40.7 / 29.8 for 1 octet, 44.9 / 37.6 for 3,
  67.7 / 55.0 for 9, 92.3 / 65.6 for 16, 254.3 / 78.3 for 64. Of 1 to 64 octets and 1 to 256 messages a read, no
  length takes more than in 3.3.0 there, with g++ 14 or clang 22; an empty line does with clang when a read holds 256
  (25.8 for 25.1).

- **A message behind its size is framed for less (Huly QB-1284).** `qb::protocol::base::size_as_header`, under the
  binary protocols, wrote the size of every message to the protocol object and cleared it before it answered. It now
  keeps the size only of a message whose octets have not all come. The answers are those of 3.3.0. Instructions of the
  framing alone, a message, 64 a read, 3.3.0 / now, behind a size of two octets: 34.3 / 29.3 with g++ 14 and 35.3 /
  28.3 with clang 22 on x86-64, 33.3 / 28.3 and 32.2 / 27.2 on arm64, 30.2 / 27.2 with Apple clang 21. With a size of
  two or four octets no length and no number of messages a read takes more than in 3.3.0. With a size of one octet g++
  14 on x86-64 takes one more a read, and a message cut in two by the reads takes one or two more a read, g++ 14 on
  arm64 apart.

- **A plain standalone client's io dispatch runs no cold call on its read path (Huly QB-1284).** The dispatch tests
  `ok()` first and the readiness after it, and the readiness alone carries a hint (`[[likely]]`). One hint over both
  (`EV_READ && ok()`) also weights the edge `!ok()` takes into the merge after the read, and clang's hot/cold
  splitting takes that merge for cold: `eof()` and `handle_post_read()` of a class that declares `on(event::eof&&)`
  or `on(event::pending_read&&)` then sit in a cold function the dispatch calls on every read. As written nothing is
  split, and the read block is entered without a taken branch, on arm64 and on x86-64. Instructions per dispatch,
  the io watcher's `invoke()` with its callees, for messages of one octet and their delimiter (Apple clang 21, arm64,
  the Release flags), 3.3.0 / now: a client declaring every notification handler 214 / 193 to read one message,
  415 / 373 to read four, 117 / 101 for a drained write; a client declaring `on(message)` alone 211 / 190,
  413 / 370, 115 / 97; a server session 1 240 / 257, 1 442 / 437, 1 184 / 164. Behaviour is unchanged.

- **`with_deadline()` and `repeat_while()` called without a token allocate no token (Huly QB-1283).** Their default
  token was a new `cancellation_token`, a state allocated at each call that nothing could cancel: neither function
  cancels it, and no caller, operation, factory or predicate can reach it. It is the empty token now (`null_token`):
  one allocation less per call -- measured on macOS arm64, a `with_deadline()` awaited to its value allocates 2 times
  (3 before), a `repeat_while()` of one round once (2 before) -- and the same behaviour: it reads not cancelled, and
  `with_deadline()`'s link to it links nothing (`WithDeadlineAndRepeatWhileWithoutATokenAllocateNoToken`).
- **`cancellation_token::on_cancel()` and `remove_on_cancel()` cost the same whatever the number of callbacks, and a
  callable stays where it was registered (Huly QB-1284).** In 3.3.0 a removal scanned the callbacks from the first
  registered: N waits parked on one token -- an actor's scope -- and ending in the order they began stepped over N^2/4
  entries in all; and the callbacks sat in a `std::vector`, whose growth, removals and `clear()` moved them (under
  Fixed). They sit now in slots that never move, in segments of 1, 1, 2, 4... slots: as many allocations as 3.3.0's
  vector at every count. An id names its slot under a generation; a removal frees the slot and the next registration
  takes it before a new one; an id is still issued once in a token's life, and a removed id never removes another
  registration. `cancel()` and the destruction of an uncancelled token visit every slot the token ever used -- a
  freed slot is taken again before a new one --, and the destruction after a `cancel()` that ran every callback visits none. Instructions per operation, here against 3.3.0, with AppleClang 21 / libc++ then g++ 16 / libstdc++
  (macOS arm64): a registration and its removal on a long-lived token 123 / 130, 88 / 92; a token made with one
  callback, which is removed, then dropped 1078 / 1133, 1042 / 1073; with eight 3503 / 3837, 3171 / 3253; with 1000
  removed oldest first 142 340 / 1 665 283, 118 061 / 1 602 922. What an observer sees: `cancel()` runs the
  callbacks in the order of their slots, so after removals a callback may run before one registered earlier (3.3.0
  moved the last callback into the removed one's place; no order was promised either way), and a callback `cancel()`
  ran is out of the token, also when it threw. `state::callbacks` is a `callback_slots` now, no `std::vector`: its
  `size()` and `empty()` count the callbacks registered as the vector's did, and `state::live_callbacks()` is that
  count. Ids are `generation << 32 | index` now, no longer 1, 2, 3...: the first is 4294967296, and a slot taken
  again gives a later generation. A program keeps an id in `id_type`, all 64 bits: one cut to 32 bits is the slot's
  index -- often 0, which `remove_on_cancel()` ignores. `state::next_id` is the last id issued, no longer a count of
  the registrations. During a registration the token moves the callable into its slot and may allocate: the callable's
  copy and move constructors, the destructor of what a move leaves behind (MSVC's STL destroys it inside the move) and
  an allocation function or new_handler the registration calls must not use the token (`on_cancel()`,
  `remove_on_cancel()`, `cancel()`) nor drop its last copy; 3.3.0 broke there too. A registered callable's call and
  destructor may do all of that. qb-io's own awaiters register no callback: each links a `cancel_hook` it embeds, which
  `cancel()` fires before the callbacks. So do three waits of qb-core now, which registered a callback in 3.3.0 --
  `co_await qb::ping()`, `co_await qb::require()` and an ask stream's `next()`: nothing is built per wait, and on a
  kill they are woken with the hooks, before the token's linked children and its `on_cancel` callbacks, where 3.3.0
  woke them among the callbacks.

- **A QUIC endpoint's `stats()` reads the backend's figures when it is called (Huly QB-1284).** 3.3.0 copied the
  backend's statistics after every drain -- twice a send -- and `stats()` returned the copy of the last drain: a reading
  was as old as that drain. `stats()` now asks the backend when it is called: a reading is never older than the call
  that makes it, and the drains copy nothing (a send costs 28 instructions less on Apple clang 21, arm64). A failed
  transport's connections and streams are still counted as none, and with no backend in place -- a start that threw --
  the last figures read are returned. What a program sees change: a reading taken between drains counts what the
  backend has done by then -- a credit-only handler's reading still precedes the credit's encoding, which the batch's
  packet drain makes after the handlers, and a read's handler still reads what the read received, not yet what it
  writes; qbm-http's HTTP/3 shutdown notice, whose wait falls back on the aggregate round trip when the backend gives no
  per-connection estimate, reads the backend's current one. The reference `stats()` returns is the same object, read
  again at each call. Witnessed in `qb-io-test-unit-quic-adapter` (`StatsReadsTheBackendsFiguresAtTheCall`).

- **A native QUIC server's turn costs what its connections with work cost (Huly QB-1284).** A server's
  `current_stats()` costs O(1) whatever its number of connections and of closes listed: the listener keeps the sums and
  the largest round-trip time as each connection changes. Its `next_timeout()` costs O(1), and a timer pass serves the
  connections due at its time only: each connection's deadline is kept in a heap, as the library reads it after the
  connection's last call, O(log N) a reading. After a call that owes the connection a write -- a read, a credit, a
  reset, a stop --, the library is read at that write instead, or by the first timer pass or `next_timeout()` before it;
  a reset or a stop, which moves none of the statistics, leaves the sums as they are.
  A drain visits the connections that have work -- a write a read
  or a credit made due, a reset or a stop not yet written, packets or events they hold --, and a drain of the packets
  also those whose deadline is due at its time, each given a write attempt: every connection when every one is due.
  Bytes that wait for the peer's credit, the congestion window or the pacing instant are not work: a read or the
  library's expiry makes the connection due. A due connection gets the attempts of one loop pass's packet drains at most
  before the endpoint's timer serves it; while that timer retries after a failed pass, the due connections are
  attempted at each drain. The events of one connection keep their order and the closes are told in the order already
  documented; no order is promised between the events of different connections (3.3.0 told them in its table's order,
  which no text promised). The endpoint keeps its connected peers in a set: O(1) a connection told connected or closed.
  Each connection's native backend object is 624 bytes larger than in 3.3.0 on Linux x86-64 with g++ 14 (2 160 bytes),
  632 on Windows x64 with MSVC 19.51 in Release (2 080 bytes) -- 200 of them the
  listener's own state, which every connection carries --, under 1 % of what the heap holds for a handshaken connection
  on macOS. A test-only CMake option, `QB_TESTS_QUIC_SERVER_ORACLE` (refused with `QB_INSTALL`),
  compiles into qb-io an oracle that checks the listener's kept state after each of its calls; qb's QUIC suites link
  qb-io's hooks variant, which always holds it.
- **A broadcast reads the sessions registered now, whatever the registry held (Huly QB-1284).** `io_handler::stream()`
  and `stream_if()` find their sessions in O(sessions registered). The registry's table keeps every slot it grew to; a
  broadcast that walks it -- as 3.3.0 did -- and finds more than 64 slots a session plus 1 024 lists the sessions' ids
  in an index beside it, in the order it met them, and each id registered after is listed last; the next broadcasts
  walk that order, look each id up and send to what the table holds under it. The registry's erase unlists its session
  before the table erases it. The ids are unique in the index and in the table: a broadcast that finds as many sessions
  as the table holds has found each once, whatever was done through `sessions()` and wherever the allocator put a
  session; one that finds fewer -- a session put in through `sessions()` -- walks the table and lists its sessions
  again. The id of a session taken out through `sessions()` (erased there, or cleared) is dropped by the broadcast that
  misses it, or by a registration or an unregistration that finds more ids than twice the sessions, a lookup each. The
  index is dropped, its storage given back, once the sessions fill the table back (16 slots a session plus 1 024). A
  broadcast sends to the sessions registered when it starts, as before: in the table's order when it walks it, in the
  index's when it reads it -- the ids the walk that started it met, in that walk's order, then the sessions in the
  order they came. Nothing rehashes the table: an iterator into `sessions()` stays valid wherever it did. A program
  that never broadcasts pays nothing at a registration or an unregistration; while the index is kept, a registration
  allocates its place in it. A registry copied carries its sessions and its cap and no index -- the index's places name
  one another, and copied they named the source's --: the destination lists its sessions at its first broadcast that
  walks a sparse table. `io_handler` declares its two copy operations and no move: a move copies, as in 3.3.0, whose
  declared destructor left none -- the source keeps its sessions, whose `server()` names it, and its index.
  `io_handler` is 64 bytes larger than in 3.3.0 (136 bytes on Linux x86-64 with libstdc++).
- **A uuid's hash reads its 16 bytes (Huly QB-1284).** `std::hash<qb::uuid>` builds no text and allocates nothing,
  and is `noexcept`: each half of the id goes through MurmurHash3's 64-bit finalizer, the high one before it meets the
  low one, so that ids which differ in one byte, in one half, in both alike, or which count upwards spread over the
  slots of `qb::unordered_map` and `qb::unordered_flat_map` as random ids do. A lookup, an insertion and an erasure in
  `io_handler`'s session table hash that way. A value is the process's, as any `std::hash`: nothing in qb stores or
  sends one. A value, and with it the order a table keyed by uuid walks in -- a broadcast's, a walk of `sessions()` --,
  is the same on every platform of one byte order: the text's hash was the standard library's, and differed between
  libstdc++, libc++ and MSVC.
- **A QUIC connection's close reads its own streams' entries (Huly QB-1284).** `quic::io_handler::clearSessions(connection_id)`,
  which qb's facades call at each connection's close, reads the stream ids an index keeps for that connection -- each
  looked up in the sessions, the ended streams and the sessions taken out, in that order --, nothing the other
  connections hold. The index learns an id where one of the three tables takes a key in and forgets the connection at
  its close; an id whose entries left stays listed until the connection's list, grown to twice what its last compaction
  left, keeps the ids a table still holds, once each. It counts the sessions it was told of: when a session put in or
  taken out through the mutable `sessions()` makes that count differ from the table's size, the close walks the three
  tables, as it did, and makes the index again from them; so does it when a list could not grow. One put in and one
  taken out together keep the count: the closes of the one put in's connection then leave it registered while the count
  holds. A close leaves nothing of its connection in the index, whatever the destructors it runs put back: a sibling
  one of them takes out, a stream it ends, a stream it admits and takes out are cleared with the rest; a session it
  admits under the connection outlives that close, registered and listed, and the next close of that connection id or
  `clearSessions()` lets it go. The close through the index lets the sessions go in the order their ids were listed, a
  walking close in the table's. A settlement of the sessions taken out lists the ones left unended in one walk of
  their table, then settles each. The id-only `session()`, `session_handle()`, `stream_session()`,
  `flush_stream_session()` and `finish_stream_session()` say what they read: every session when no connection 0 holds
  the id -- on a server, name the connection. `quic::io_handler` occupies 200 bytes on macOS arm64 with libc++ (40
  in 3.3.0), and each facade is larger by the same amount.

- **A QUIC close tells the code its CONNECTION_CLOSE carried -- on this side, the code it wrote (Huly QB-1284).**
  `event::connection_closed::error_code` is the QUIC error code of the CONNECTION_CLOSE that ended the connection: the
  one the peer sent, or the one this side wrote, told when its CONNECTION_CLOSE was written; 0 when none was exchanged
  -- nothing written, or a packet built and not kept (its push failed after ngtcp2 wrote the frame). A packet kept --
  built and handed to the endpoint, which can still drop it -- tells its code. Inside the handshake an application
  close goes as the transport's APPLICATION_ERROR (0x0c), which the peer reads in its transport space: there the
  application's code survives on this side alone. A library's number never stands for the code: ngtcp2's own error is
  said in `reason_phrase`, after the reason (`ngtcp2_strerror()`: "QUIC packet write failed: ERR_NOMEM"). The code a
  close tells and the code its CONNECTION_CLOSE carries are one value. What an application of 3.3.0 reads differently,
  on both sides of one close: the side that closed read 0 where its close carried INTERNAL_ERROR or an alert, and
  ngtcp2's error number where a library error closed it (a handshake that timed out: 236) -- it now reads the code its
  close wrote (there INTERNAL_ERROR, 1); the peer read `application_close`, code 0 and "QUIC connection close
  received" for every close -- it now reads the close as it was sent (the Added entry on the peer's close): the reason
  the closing side wrote as its phrase, its type, its code. Both ends read the same `error_code`; their `reason`
  differs where the closing side names its own failure (`buffer_overflow`, `protocol_error`) and the peer the close it
  received (`transport_error`). A close of this side, site by site, what 3.3.0 told, then what is written and told now:

  - a stream queue overrun (2 sites): 0, the wire carrying an application close of code 0; now INTERNAL_ERROR, told
    0x1;
  - a DATAGRAM the configuration refuses (4 sites): 0, nothing written (closed locally); now INTERNAL_ERROR, told 0x1;
  - the client's ALPN check: 0, the wire carrying an application close of code 0; now CRYPTO_ERROR +
    no_application_protocol, told 0x178;
  - a library error -- a read, a timeout's handling, a credit update, a packet write: ngtcp2's error, negated; now the
    code its CONNECTION_CLOSE carries -- CRYPTO_ERROR + the alert, or INTERNAL_ERROR, where the TLS stack or qb
    failed, else what ngtcp2 infers from its error --, and 0 for a packet write, which writes nothing;
  - an Initial refused, a connection not allocated: ngtcp2's error cast to 64 bits; now nothing written, told 0;
  - an application close: the code passed, while the wire carried 0 for a code past 2^62; now told as written, 0 past
    2^62;
  - a close before any connection: the code passed; now nothing written, told 0;
  - the idle timeout: 0, nothing written, as now.

  Witnessed in `qb-io-test-system-quic-handshake` on a loopback pair, each end telling the code that travelled
  (`ALocalFailureTellsTheCodeItWrote`, `TheAlpnChecksCloseTellsTheCodeItWrote`, `AnApplicationCloseTellsTheCodeItWrote`,
  `TheIdleTimeoutTellsZeroOnBothEnds`), and in `qb-io-test-system-quic-native-alloc-failure`.

- **A QUIC server tells its peers' closes last in a drain, in the order of their connection ids (Huly QB-1284).** In
  3.3.0 a server's drain told each connection's events in the order of its table, a hash table, each close where it fell
  among them: the closes of three peers that one `close()` ended came out `3 1 2` with libstdc++, and those of two peers
  `2 1` with MSVC, whose `std::hash` differs. qb's native backend now tells the other events of a drain in the order it
  gathered them -- still the table's --, then the peers' closes, sorted by connection id: a connection's close is the
  last event told of it. The close a server's `close()` makes (connection 0's) is told first in its drain, also when a
  drain an allocation refused left the peers' events behind; a failed transport's closes are the endpoint's own: the
  peers', then connection 0's. Since the peers' closes come last, a peer whose handshake completes in the drain where
  another peer closes is told `connected` before that close, on every platform; 3.3.0 told the two in its table's order,
  which with g++ put the close first when peer 1 closed as peer 2 completed its handshake. In that `connected` handler
  the closing peer is still one of the server's peers: `open_bidirectional_stream()` and `open_unidirectional_stream()`
  without a connection id -- connection 0, the sole peer -- throw "Cannot open a QUIC stream on connection 0: the server
  has several peers", and `send_datagram()` without an id or `close_connection(0)` acts on no connection, where 3.3.0,
  in that case, acted on the new peer. Name the peer by the id its `connected` event carries. The order of the closes is
  witnessed in `qb-io-test-system-quic-handshake` (`ThePeersAServersCloseEndsAreToldInTheOrderOfTheirIds`,
  `AConnectionsCloseIsTheLastEventToldOfItInADrain`, `AServersCloseTellsConnectionZerosCloseFirstInItsDrain`) and
  `qb-io-test-system-quic-native-alloc-failure`
  (`ThePeersAServersCloseEndsAreToldInTheOrderOfTheirIdsAcrossADrainAnAllocationRefused`); the `connected` first and the
  calls without an id in `qb-io-test-system-quic-handshake`
  (`APeerWhoseHandshakeCompletesInTheDrainWhereAnotherPeerClosesIsToldConnectedFirst`) and
  `qb-io-test-unit-quic-adapter` (`TheCallsWithoutAnIdInTheNextPeersConnectedNameNoPeerWhileAClosingPeerIsListed`).

- **`socket::set_nonblocking()` is one system call on POSIX (Huly QB-1284).** It sets the mode with one
  `ioctl(FIONBIO)` where 3.3.0 made two `fcntl()` calls (`F_GETFL`, `F_SETFL`), as libuv and nginx set it; `fcntl()`
  stays for a descriptor that answers `ENOTTY`. `test_nonblocking()` reads the mode as before, and Windows is
  unchanged. With the loop's close after the peer (below), which sets no mode on a descriptor its object's `start()`
  made non-blocking, a server's one-shot connection makes one `ioctl()` at its accept and one at its start and no
  `fcntl()`, where 3.3.0 made four `fcntl()`; a client, one at its connect and one at its start. Witnessed in
  `qb-io-test-system-socket-error-paths`: the mode set and cleared, then read back, on a TCP, a UDP and a UNIX socket.

- **A TLS failure is told in `event::disconnected`, never as a clean end, and a connect that fails tells why (Huly
  QB-1284).** In 3.3.0 these ends of a TLS connection read as the peer's clean close -- reason 0, no error -- or carried
  the error a teardown call left: a handshake that failed (a certificate the client refused); a handshake the peer
  ended before it completed, on either side; a fatal alert the peer sent; a record the client could not decrypt; a
  stream that ended without the peer's `close_notify` (its FIN alone, mid-stream or before its first octet); a read or a
  write OpenSSL failed with no system error set; and a handshake, a read or a write OpenSSL suspended for a callback qb
  never resumes (a certificate callback that asks to be called again: `SSL_ERROR_WANT_X509_LOOKUP`). The TLS socket
  took every `SSL_read()` of 0 for the peer's `close_notify` without asking `SSL_get_error()`. Each is now told with the
  error of the call that failed -- never a teardown call's, never nothing --: `error_code` in a category of its own and
  OpenSSL's reason in `message`, on Boost.Asio's precedent, whose names it keeps. The header is
  `<qb/io/tcp/ssl/error.h>`, with no OpenSSL in it:

  - `qb::io::ssl::openssl_category()`, "qb.ssl": OpenSSL's packed code for the SSL library's reason for the call --
    the first entry of OpenSSL's queue that is the SSL library's, never another library's entry queued before it nor
    the "record layer failure" OpenSSL 3.2 and later raise after a record-layer fault; the queue's first where the SSL
    library raised none; the queue left as the call left it, for the application to read back -- but for its marks,
    and for a datum that is no string (raised without `ERR_TXT_STRING`), put back without it. `message` reads, for
    instance, "certificate verify failed: self-signed certificate" or "decryption failed or bad record mac"; an
    alert's text differs between OpenSSL versions, so a protocol compares the code, never the text;
  - `qb::io::ssl::stream_category()`, "qb.ssl.stream", whose values are the scoped enumeration `qb::io::ssl::error`:
    `stream_truncated`, a stream cut without the peer's `close_notify` (its `message` OpenSSL's "unexpected eof while
    reading"); `unspecified_system_error`, an `SSL_ERROR_SYSCALL` with no system error set and nothing queued (a system
    error OpenSSL queued is told as itself); `unexpected_result`, an answer of `SSL_get_error()` qb does not handle,
    named in `message`; `handshake_not_completed`, the peer ended the stream properly -- its `close_notify`, or its FIN
    where the application set `SSL_OP_IGNORE_UNEXPECTED_EOF` -- before the handshake completed, never a clean end
    whoever ended it, `message` saying which; and `setup_failed`, a TLS setup refused before any handshake (under
    Fixed).

  A reset tells its system error, ECONNRESET, inside the handshake too, on both sides. `qb::io::ssl::error` is a scoped
  enumeration, as `std::errc` is: it compares with an `std::error_code` -- `event.error_code ==
  qb::io::ssl::error::stream_truncated` --, never with an `int` such as `event.reason`. The two categories are qb-io's
  own objects, defined in every build, never destroyed -- usable at any time, a "qb.ssl" message OpenSSL's reason
  while OpenSSL is up -- and compared by address: a process links qb-io once.

  What an application sees as an ERROR where 3.3.0 told a clean end. A SERVER, at the ends a public TLS port meets
  every day: plain HTTP sent to the TLS port ("qb.ssl", "http request"); a connect and a FIN with no octet -- a health
  check -- and a client that leaves without `close_notify` (`stream_truncated`); a client that resets (ECONNRESET). A
  server has nothing to recover from a truncation -- its peer left -- and logs it at the level it chooses. A CLIENT,
  where its peer closed without `close_notify` -- a server that cuts its stream, or closes "at once" --: a truncation
  it may tolerate where its own framing says the message is whole. qb-io tells it; the protocol decides: OpenSSL 3
  reports it an error unless the application sets `SSL_OP_IGNORE_UNEXPECTED_EOF`, as curl and nginx do, and RFC 9112
  section 9.8 makes a close-delimited HTTP response complete only after a closure alert. An application that sets that
  option gets the clean end it asked for, once the handshake has completed. Unchanged: the peer's `close_notify` is the
  one clean end of an established stream (`SSL_ERROR_ZERO_RETURN`), and a write refused after this side's
  `close_notify` tells EPIPE (WSAESHUTDOWN on Windows).

  The record. The TLS socket records the failure in the call that met it -- three integers, no string: the message is
  built when asked, from OpenSSL's reason for the code and the verification's own -- and leaves the thread's error at
  `qb::io::ssl::failure_marker`: `std::errc::protocol_error`, EPROTO, on Windows the C runtime's 134, which no Winsock
  call answers; never 0 nor a would-block. `ssl::socket::tls_failure()` and `tls_failure_message()` read it. The three
  async bases tell it in `event::disconnected` where they keep a call's own error -- a read that failed with no reason
  and its protocol ok, a write the socket refused --, never for a lingering close or an end a reason made. The record
  is the first failure met -- a call made again keeps it --; it is kept after the end and travels with a move, the
  moved-from socket answering none; a connect begun on the socket clears it (each connect entry, and the async
  connector for a STARTTLS one). A transport of the application's own that holds the TLS socket as a member (its
  `is_secure()` true) forwards the record by saying so, `using tls_failure_type = qb::io::ssl::error;`, beside
  `tls_failure()` and `tls_failure_message()`; without that line neither is called and it is told
  `std::errc::protocol_error` in `std::generic_category()`, a protocol error by name on every platform. What qb asks of
  a TLS session is asked of `ssl::socket`, itself or as a base: a socket of the application's own that has a
  `handshaking()`, a `close_notify()` or a `release_handle()` for a use of its own is served as in 3.3. An end whose
  message cannot be built -- an allocation that fails -- is told with its `error_code` and an empty `message`, never
  dropped. After a TLS failure an object's `system_error()` answers the marker; its event's `error_code` is the failure.
  A plain transport records nothing, and its event is built as before: its EPROTO stays the system's.

  A failed connect tells what failed it. The async connector hands its completion a socket that is NEVER open -- the
  empty one it always was -- and that carries, for a TLS handshake that failed, `tls_failure()` and
  `tls_failure_message()`, on the direct path and STARTTLS's alike. The thread's last error in the callback is the
  connect's own, kept where the failure is met and set just before the call: the handshake's (the TLS marker for a
  failure recorded, ECONNRESET for a reset), the refusal, ETIMEDOUT for the deadline and for an address's share of it,
  for no address the resolver's system code, else EADDRNOTAVAIL; over several addresses, that of the attempt that
  ended the run, the last's when each failed. In 3.3.0 it was the connector's own `shutdown()`'s (ENOTCONN on macOS)
  for a handshake that failed, a refusal and a reset, and nothing of it was documented. A `co_await tcp::connect()`
  still resumes with an empty optional on every failure, and a named awaiter tells why: `error()` --
  the socket's record for a handshake that failed, the resolver's answer for a name with no address, else the system's
  error above -- and `message()`, OpenSSL's reason, or the resolver's sentence where its code has the resolver's own
  category, on POSIX. `message()` is empty for a system code, which every resolver answer is on Windows:
  `error().message()` reads one on every platform (`auto op = connect<transport::stcp>(remote, 5s); auto socket =
  co_await op; if (!socket) log(op.error().message());`).
  Witnessed in `qb-io-test-system-tls-close-notify` (`AHandshakeThatFailsIsToldWhatFailedItNeverACleanEnd`,
  `AStreamCutWithoutThePeersCloseNotifyIsToldATruncation`,
  `AServerSessionIsToldThePlainTextAndTheCutStreamOfItsClients`, `APeersCloseNotifyThenItsFinIsTheOneCleanEnd`,
  `AHandshakeThatFailsUnderTheConnectorHandsBackASocketNeverOpenThatSaysWhy`,
  `TheQueueATlsFailureReadPutsADatumThatIsNoStringBackWithoutIt` among them) and in
  `qb-io-test-system-connector-async` (a refusal and several addresses, by callback and by awaiter).

- **A datagram to an AF_UNIX destination whose queue is full is dropped at that refusal, and counted (Huly
  QB-1284).** In 3.3.0 the send was retried until the destination read, ahead of every other datagram the object had
  to send: a peer that never reads stalled it for good. A full queue is now that destination's alone: the datagram is
  retired and counted (`transport::udp::dropped_writes()`), and the queue goes on. Linux holds
  `net.unix.max_dgram_qlen` + 1 datagrams at a socket that is not connected to the sender (11 at the kernel's default,
  513 where systemd raised it), macOS 4096 octets (`net.local.dgram.recvspace`): a burst past that to a peer that has
  not read loses the rest, as a UDP peer does. On Linux a socket connected to its peer waits for it -- the kernel
  wakes the sender as that peer reads --, so a one-to-one sender made from a connected `io::socket` loses nothing; on
  macOS it drops there too, since XNU reports such a socket writable while it refuses every send. The sender's own
  send buffer full is waited for, without spinning, whoever the datagram is for: Linux reports an AF_UNIX datagram
  socket writable only once its peers have read down to a quarter of that buffer, so an async object tries a kept
  datagram again by itself, 1 ms after it was kept, the wait doubled each time it is kept again, 50 ms at most -- and
  under io_uring once more at the loop's next iteration --; it leaves within 50 ms of the room its peers make, and the
  waits begin at 1 ms again for the datagram behind it. A publication made outside the dispatch of a message has the
  kept datagram tried at the loop's next iteration. What is published meanwhile queues up to `max_write_buffer_size()`
  (200 MB by default): a datagram past it is refused -- `transport::udp::publish_to()` and `out() << x` answer
  `EMSGSIZE` --, and an async object's own `publish(x)` / `object << x` ends the object with `buffer_overflow` (under
  Fixed). A datagram with NO destination, which a connected socket sends to its peer, is not tried later: it waits for
  a writability, which comes, for a peer that reads, once everything charged to the socket is that peer's. A socket
  that also sends to other sockets by name, one of which leaves more than a quarter of the send buffer unread, then
  waits for that socket to read, or for the object's next read: name the peer, and the datagram is written without
  waiting for a writability.

- **`io_handler::extractSession()` refuses at compile time a session whose member `inactivity_timer_t` names a timer it
  cannot stop (Huly QB-1248).** `extractSession()` now stops the inactivity timer of the session it extracts (under Fixed:
  "A session whose transport was extracted is no longer dispatched, nor timed out"), and `inactivity_timer_t` is the
  name it reads first to find it: a public member type naming a public base of the session that is a `with_timeout`
  (`use<T>::timeout`) or has exactly one as a base, stopped through that `with_timeout`; an alias of a reference to the
  base counts as the base. A public one that names a `with_timeout` no public base of the session's is -- the session
  itself, a type the session only converts to -- no longer compiles where the session is extracted, the
  `static_assert`'s message its only error; in 3.3.0 the name meant nothing to qb. Any other member of that name -- a
  type that is no `with_timeout` and has none, a data member, a function, a name the session keeps private -- is the
  program's, as in 3.3.0, and is left alone: the session's timer is then found by its type.

- **A TLS connection this side ends sends `close_notify` before the FIN, and never waits for the peer's: an OpenSSL
  peer reads a clean end of stream where it read an unexpected EOF (Huly QB-1270).** TLS has its own end of stream,
  and 3.3.0 sent none: a browser, curl, nginx or any OpenSSL 3 program that read a connection qb had ended got
  `SSL_ERROR_SSL` with `SSL_R_UNEXPECTED_EOF_WHILE_READING` -- a stream it cannot tell from a truncated one, which
  matters for a body the end of the connection delimits. It now reads this side's last bytes, then
  `SSL_ERROR_ZERO_RETURN`, then the FIN (measured against a raw OpenSSL peer, client and server, OpenSSL 3.5.7 on
  Linux, 3.6.3 on Windows, 3.5.9 and 4.1.0 on macOS, TLS 1.3 and 1.2). On the wire: one alert record more per
  connection.
  Where it is sent: a standalone object's `dispose()` after its `disconnect()`, `disconnect_now()`, a framing error or
  the end of `close_after_deliver()`, while the transport still owns the descriptor, which then goes to the loop -- or
  is closed at once, with `set_linger(zero)` or after a size guard: the bound decides how long the peer is waited for,
  not whether the stream is ended properly; a server session's `disconnect()`; a session's lingering
  `close_after_deliver()`, after the delivered bytes and before the half-close -- the peer's own `close_notify` then
  ends that linger as its EOF does; a session that closes at once and the destructor of a stream still connected that
  has nothing left to write, from `ssl::socket::disconnect()`; a direct `ssl::socket::disconnect()`.
  Where it is not: before the handshake completed; after a fatal TLS error -- a peer's bare EOF is one for OpenSSL 3
  and 4; after a reset, a socket error after which OpenSSL forbids `SSL_shutdown()` -- `ssl::socket::read()` and
  `write()` record this side's end when they meet one (with OpenSSL 4, which ends the session itself there, OpenSSL's
  state holds it), and so does a write the socket refused after the peer's `close_notify` was read --, and nothing more
  is written into that connection, no SIGPIPE raised; and when the connection ends with output still queued, whoever
  ended it: that output is dropped, as before, so the stream is cut, and an alert would tell the peer that a truncated
  reply is whole. Such a peer reads the unexpected EOF it read before. What is queued is read before
  `on(event::disconnected&&)` runs and again after it, and the stream is judged before it: a hook that empties the
  queue, as a reconnecting client does with the bytes of a dead connection, or that closes the transport itself, does
  not make a cut stream whole. A stream closed or destroyed with output still queued and never disposed -- a client
  destroyed while connected, a server destroyed with its sessions, an explicit `stream::close()` -- is cut the same way
  (`stream<>` and `ostream<>` end the session quietly before they drop it), and a session extracted with output still
  queued (`io_handler::extractSession()`) leaves a stream that goes on under its next owner and ends without the alert
  (`ssl::socket::mark_cut()`).
  The peer's own `close_notify` is answered: each side sends its alert before it closes its sending direction,
  whoever was first (RFC 8446 6.1). A connection whose peer ended the TLS session with its alert gets this side's own
  before the close, once and without blocking, when nothing queued is dropped: a peer that sends its alert and then
  waits for this side's reads a clean end where it read an unexpected EOF; one that closed right after its alert has
  left, and the answer is one write nobody reads -- no signal, no error reported, the session still resumable.
  It never holds a close: one `SSL_shutdown()` call, on a socket made non-blocking for it; a socket that cannot take
  the alert (a full send buffer, a record OpenSSL could not write whole) is closed without it, and nothing that call
  raises is left in the thread's OpenSSL error queue. The loop still reads the descriptor raw after the alert: what the
  peer answers, its own `close_notify` included, is dropped as bytes, and its EOF ends the close at once.
  After its alert a TLS stream takes no more output. A session whose lingering `close_after_deliver()` has begun and
  is published to again -- a broadcast that reaches it, a late reply -- fails that write and is released at once, as
  before; `ssl::socket::write()` reports it as the error of a write after a shutdown, never as a would-block an
  earlier call left behind. What qb-io cannot know is what the application still meant to send: to abandon a message
  half-way, call `transport().quiet_shutdown()` before `disconnect()`.
  The client `SSL` object is no longer put in OpenSSL's quiet-shutdown mode at connect; an `SSL` handle or a context
  of yours that sets it keeps it, and sends no alert. Kernel TLS is not enabled by qb: with it the loop would not read
  the descriptor raw, so close such a connection at once (`set_linger(qb::duration::zero())`). A direct
  `disconnect()` is still a TCP shutdown in both directions: with input unread it is a reset on Windows, which
  destroys what the peer has not read yet, the alert included. Instructions (callgrind, g++ 14, nothing timed): a TLS
  round trip of a client and its session, and a plain TCP round trip, are level; the close pays for the alerts, each
  sealed by the side that sends it and read by the other -- a TLS connection its client ends, its server answering,
  costs 41 235 where it cost 31 138.

- **A standalone qb-io stream object that ends its own connection gives its descriptor to its thread's loop, which
  closes it after the peer: its `transport().is_open()` is false from `dispose()` on, and `set_linger()` bounds that
  close (Huly QB-1270).** So does a server session that ends its own connection with nothing left to write. What a
  program can observe, point by point (the defect this replaces is under Fixed; an acceptor and a datagram object keep
  their socket, and a session that is not handed over keeps its transport until it is destroyed).
  `on(event::disconnected&&)` and `on(event::dispose&&)` run when they ran: in the pass that tears the connection
  down. Inside `on(event::dispose&&)`, after a connection the object ended itself, the transport is closed -- no
  handle, no peer endpoint -- as it always was after a connection the peer ended; in 3.3.0 it was the half-closed
  socket. Read the peer in `on(event::disconnected&&)`. A server's `disconnected(id)` override that looks a session up
  finds the same for a session whose descriptor went to the loop.
  `set_linger()` is no longer a server-session knob alone. For a standalone object it is how long the loop keeps the
  descriptor after `dispose()`, waiting for the peer to close: 2 s by default; zero or less closes inside `dispose()`,
  a reset if the peer's bytes are unread -- and right after a TLS 1.3 handshake the server's session tickets are, until
  a dispatch reads them: a client that wants its FIN reads once first, or keeps a non-zero linger (`input<>` and
  `output<>` carry no bound of their own: 2 s). The linger does nothing for the two other closes at once: a size guard
  closes at once whatever it is, and so does a client destroyed while connected (`disconnect()` it and let the loop
  run a pass before it dies). Its `close_after_deliver()` ends the same way once its output is delivered, so that
  close is the loop's too and takes the 16 MiB budget below: a peer that never stops writing is cut there, not at
  `linger()`. For a session `set_linger()` still bounds the linger of `close_after_deliver()`, which is unchanged and
  bounded in time alone, and it now also bounds the loop's close after a `disconnect()`, or a framing error, that found
  everything written. `disconnect()` stays the abort: the session is released at the next dispatch, what it had queued
  is dropped with it and its socket closed at once.
  The loop's close reads the descriptor with `MSG_DONTWAIT` on POSIX, whatever mode the application left, and sets no
  mode on a descriptor its object's `start()` made non-blocking; a transport never started is made non-blocking first,
  and so is every descriptor on Windows, whose reads take no such flag. A program that blocks in `async::run()` until
  its loop is empty returns when its last closing socket is gone: at once when the peer closes on the EOF or
  `linger()` is zero, `linger()` later against a peer that stays silent. An engine never waits: its cores stop and
  their sockets close with them -- a core now clears its loop once more after its last actor is destroyed, so what an
  actor's destructor left there -- a closing socket, a timer, a deferred callback, a watcher -- goes with the core under
  `start(false)` too, where it stayed in the caller's loop; a coroutine such a destructor queued is destroyed, never
  run. The bound runs on the loop: a thread that stops running its loop keeps the descriptor until the loop runs a
  pass, is cleared or the thread ends.
  A connection qb-io's own size guards end (`message_too_large`, `buffer_overflow`), or that is disconnected with one
  of those reasons, is closed at once -- a client's in `dispose()`, a session's with the session, as before. Two limits
  a program cannot set: a loop holds at most 64 closing sockets -- one more closes the oldest at once -- and reads
  about 16 MiB of each (counted after each pass of up to 64 KiB) before it closes it at once. When the system refuses
  a descriptor to a TCP connect or an `accept()` (`EMFILE`, `ENFILE`), the thread's closing sockets are closed at
  once, oldest first, and the call is made again -- an `accept()` only where the refused connection is still in the
  backlog: macOS has taken it off the queue and closed it by then, so there the failure is returned as it came, and
  the next connection finds the descriptors.
  Unchanged: an object destroyed while still connected closes at once; an acceptor keeps its listening socket and its
  port; a datagram object that ended itself keeps its socket; a session that lingered through `close_after_deliver()`
  is closed when that linger ends, with no second wait. A TLS connection also tells its peer that it ends: the entry
  above. Instructions (callgrind, g++ 14, nothing timed): the read and write path of a loopback echo is level; a
  connect and an own-ended close whose peer closes on the EOF costs about 2 000 instructions more (5 752 to 7 751), a
  server-session churn about 1 600 (10 419 to 12 032).

- **A channel's plain `send` / `recv` awaiters keep their ready and resume inlined whatever the unit's inlining budget
  (Huly QB-1225).** `send_awaiter::await_ready` / `await_resume` and `recv_awaiter::await_ready` / `await_resume` carry
  `QB_GNU_ALWAYS_INLINE`, a new macro of `qb/utility/branch_hints.h` beside `QB_MSVC_FORCEINLINE`:
  `[[gnu::always_inline]] inline` under GCC and Clang, plain `inline` on MSVC, which inlines them on its own and
  refuses `__forceinline` into a coroutine (C4714). g++ spends one `inline-unit-growth` budget per translation unit,
  and a unit that also instantiates the timed awaiters (`recv_for`, `send_for`, `select`) ran out of it on the four
  small members every message passes through, called out of line from every coroutine of the unit. Measured on g++ 14
  (x86-64) in a benchmark unit that also instantiates the timed awaiters: 477 179 -> 422 089 instructions per
  `BM_Channel_SendRecv/2048` iteration (-11.5 %, 27 fewer a message), 4.0 to 5.1 % faster at 64, 512 and 2 048
  messages; a unit that inlined them already loses nothing. MSVC's code is unchanged by the macro.

- **`qb::allocator::base_pipe::allocate_back()` keeps only its fast path inline (Huly QB-1283).** The
  room-after-the-end case -- `_end += n` -- is all that is inline; compacting (`reorder()`) and growing are
  `allocate_back_slow()`, private, out of line and cold. Whole, the function's size decided whether a caller inlined
  it, and the caller's budget moved under it: once a protocol's `onMessage()` may throw (the entry on handlers that
  throw, under Fixed), g++ 13.3 stopped inlining one of the two appends of a session's `*this << text << end`, one
  out-of-line call more per echoed message. Counted against 3.3.0 with g++ 14 (callgrind, nothing timed), the framing
  benchmark reads 168.0 -> 161.5 instructions over a heap-held pipe and 154.0 -> 161.0 over a stack-local one.

- **`qb::allocator::pipe` grows a null pipe to its initial size, not twice it (Huly QB-1248).** From the null state --
  a moved-from pipe, and every copy, whose constructor starts from null -- `allocate_back()`'s slow path doubled
  `_factor` before it computed the first capacity, so in 3.3.0 the first write took 8192 elements where a
  default-constructed pipe holds 4096: a copy of a pipe of up to 4096 elements took 8192, and so did a moved-from pipe
  written again. The first step is the initial size now; past it the loop doubles as before, and the fast path and the
  eager default constructor are unchanged. A null pipe filled in steps past 4096 elements reallocates once more on the
  way (4096, then 8192, copying what it holds, at most 4096 elements), as a default-constructed pipe always did.

- **An icase map folds a key the caller gives up where it is, instead of copying it first (Huly QB-1216).** In 3.3.0
  `qb::string_to_lower::convert()` had overloads for a string literal, a `const std::string &` and a
  `std::string_view`, so `emplace()`, `try_emplace()` and `operator[]` given an rvalue `std::string` copied it, folded
  the copy and dropped the original -- one allocation a key past the small-string capacity. An insert now folds such a
  key where the caller holds it and moves it into the map as it is: no string is built. That fold writes only the bytes
  it changes: a key already lowercase (the name of a query parameter, of an HTTP/2 header) reaches the map unwritten.
  What a caller can see: a `std::string` passed as a non-const rvalue is given up, inserted or not. A key the map did
  not hold is moved into it. A key it already holds stays with the caller of `try_emplace()` or `operator[]`, not
  moved from but FOLDED -- the fold comes before the map can say whether it holds the key -- and `emplace()` leaves it
  as the base map's `emplace` leaves an argument it does not insert (`qb::unordered_map` only reads it). In 3.3.0 such
  a key was copied and left as it was; an lvalue, a const string, a view and a literal still are. A trait of your own
  gets the same path by offering `static void fold_in_place(char *, std::size_t)` and naming itself, `using folds_as =
  <the trait>;` (under Fixed); otherwise the map converts every key it inserts, as before.
  `string_to_lower::convert()` keeps the three overloads of 3.3.0 -- a string literal, a `const std::string &`, a
  `std::string_view` -- and called directly with an rvalue it still returns a folded copy and leaves its argument as
  it was. Under the default trait a lookup never consumes its key: `convert()` takes it by const reference, and a key
  longer than the stack buffer is converted from a const view of it. A lookup that converts under a trait of your own
  hands `convert()` what 3.3.0 handed it: a const view of the key where the base map looks a view up and the trait's
  `fold()` is callable, the caller's key as it was passed otherwise.

- **`uri::decode()` and `uri::encode()` build their result once, and a query's keys and values are decoded where they
  stay (Huly QB-1248).** In 3.3.0 `decode(std::string_view)` and `encode(std::string_view)` grew their result one
  `push_back()` an octet -- a capacity test, a length store and a terminator each -- and told one octet from another by
  a chain of comparisons. `decode()` now sizes its result to its source (a decoded text is never longer), writes it
  through a pointer, reads the two digits of a `%XX` in the class's hexadecimal table and cuts the string to what it
  wrote; `encode()` counts the octets it escapes in a first pass, one table lookup an octet, and allocates exactly
  what it writes -- its result was reserved at three times its source and kept that capacity (a 1 000-octet text with
  nothing to escape held 3 000). The query reader assigned each decoded key and value from a temporary; each is now
  built by `decode()` in the string it stays in. What the three return is unchanged, octet for octet:
  `qb-io-test-unit-uri-parse` holds `decode()` to the rule for the 299 593 texts of up to six octets over an alphabet
  of every kind the rule tells apart, for the 65 536 pairs of octets after a `%` and across the small-string boundary,
  and `encode()` for each of the 256 octets and the 37 449 texts of up to five. Measured on an i9-12900K in interleaved
  rounds, before -> after. MSVC 19.51: `BM_Uri_Decode/1024` 1 404 -> 748 ns, `BM_Uri_Encode/1024` 1 679 -> 976,
  `BM_Uri_ParseQueryHeavy` 2 499 -> 1 841 at sixteen keys and 10 073 -> 7 796 at sixty-four. g++ 14:
  `BM_Uri_Decode/1024` 1 315 -> 578 ns and 35 295 -> 15 691 instructions, `BM_Uri_ParseQueryHeavy` at sixteen keys
  1 452 -> 1 205 ns, `BM_Uri_Encode/1024` 35 452 -> 18 545 instructions. g++ 13.3: `BM_Uri_Decode/1024` 1 363 -> 583
  ns, `BM_Uri_ParseQueryHeavy` at sixteen keys 1 525 -> 1 180.

- **A `qb::io::uri` costs less to read than in 3.3.0, short or long (Huly QB-1284).** The authority is read once, by a
  table that also says whether it holds an `@` or a port to look for; 3.3.0 put each octet through a chain of tests,
  then went over the authority again for the `@` and once more for the port. A reference -- what the constructors
  read -- and each form of a request target are functions of their own: a reference pays for no test of the others.
  What each of them answers is not changed by this. Counted in instructions on 1 154 texts, among them every length
  from 0 to 64 of a host, a user info, a path, a query and a fragment, with g++ 14 and clang 22 on arm64 and x86-64
  and with Apple clang 21: no text takes more than in 3.3.0. `https://` goes from 396 to 316 with g++ 14 on x86-64,
  `http://a.b/c` from 575 to 453, and an address of 76 octets that has every part from 3 548 to 2 689.

- **`qb::deadline` is an instant of the monotonic clock (Huly QB-1199).** In 3.3.0 its `at_ns` held a date --
  nanoseconds since the Unix epoch, built from `ctx.time()`, the core's sample of the wall clock -- so a step of the
  time of day spent or extended a chain's budget: 120 s forward, a 60 s budget read 0 left 1 ms in and `ask_by` failed
  without sending; 30 s back, a 200 ms budget read 29.9 s left 300 ms in. `at_ns` now counts `qb::mono_now()`'s
  nanoseconds since its epoch, and `deadline_in`, `remaining` and `ask_by` read that clock as the core samples it --
  once per pass, as `ctx.time()` sampled the date -- so `remaining` right after `deadline_in` still reads the budget
  exactly. On Linux a deadline no longer counts a system suspend, as no loop timer does.
  `qb::deadline_at(qb::mono_time)` (under Added) builds one from an instant, `mono_time::max()` a deadline never met;
  `deadline{0}` is still already spent. **A hand-built `at_ns` must change:** a value made from a date --
  `qb::unix_nanos(qb::wall_now()) + d`, `ctx.time() + d` -- now lies decades ahead of the monotonic clock and never
  expires; write `qb::deadline_in(ctx, d)` or `qb::deadline_at(qb::mono_now() + d)`. A debug build asserts when an
  `at_ns` is within ten years of the time of day, wherever a deadline comes in from outside -- built from an instant
  (`deadline_at`) or read (`remaining`, so `ask_by`) --; no monotonic deadline comes near the date, and the two "no
  deadline" spellings, `deadline_in(ctx, qb::duration::max())` and `deadline_at(qb::mono_time::max())`, land centuries
  past it (a host whose clock was never set -- before 2001 -- checks nothing). A release build compiles the check
  out. **A deadline no longer travels:** it is an instant of this boot's monotonic clock, read as decades ahead or long
  past by another process, another host, or this one after a reboot -- send what is left (`qb::remaining(dl, ctx)`)
  and rebuild it there with `deadline_in`. `remaining()` of a deadline more than `qb::duration::max()` ahead
  (`deadline{UINT64_MAX}`) now reads `duration::max()`: in 3.3.0 it wrapped negative, and `ask_by` failed at once.

- **`ask_guarded` and `rate_limiter::acquire(ctx)` drive their breaker and limiter on the monotonic clock (Huly
  QB-1199).** In 3.3.0 they passed `ctx.time()`, the wall clock, as `now_ns`: a step back stopped a limiter's refill
  until the time of day caught up (a token due in 50 ms not granted in 2 s after 30 s back), a step forward refilled it
  at once (a token due in 10 s granted 1 ms after 120 s forward), and a breaker open for 60 s admitted a half-open
  trial 1 ms after a step either way. They now pass `qb::mono_now()`'s nanoseconds, read at the call. `now_ns` is
  documented as a reading of a monotonic clock, the same one for every call on one breaker or limiter; a breaker given
  an older reading no longer wraps (Huly QB-1237, under Fixed). On Linux a cooldown or a refill no longer counts a
  system suspend. **Code that also drives one by hand must pass that clock:**
  `std::chrono::duration_cast<std::chrono::nanoseconds>(qb::mono_now().time_since_epoch()).count()`, not `ctx.time()`:
  mixed, the cooldown and the refill compare a date with an uptime. `rate_limiter` itself is unchanged, and
  `CircuitBreaker` changes only by QB-1237 and QB-1264.

- **The select registration takes a node the caller owns: `channel<T>::register_select_waiter(select_entry
  &entry, channel_select_state &state, size_t idx)`, with `unregister_select_waiter(select_entry &entry)
  noexcept` as its counterpart (Huly QB-273).** In 3.3.0 the registration took a
  `std::shared_ptr<channel_select_state>` and had no counterpart. The node (`channel<T>::select_entry`) and the state
  are the caller's, and neither may move or die while the node is linked into the channel's list: retract it with
  `unregister_select_waiter` -- or let `close()` drop it -- before either goes, copy `liveness()` before registering,
  and never touch the channel once the token reads false. A state already resolved is not linked. Registering a node
  still linked, or retracting one from a channel that does not hold it, is asserted in a debug build. A caller of the
  old signature stops compiling; the registration is meant for the select awaiters, not for application code.

- **The ask registry is constant-initialised and resolves the owner's FIFO in one inline step (Huly QB-1114,
  QB-1154).** The per-slot table of the 3.3.0 registry (QB-1104) carried a `std::map` and `unique_ptr` members, so its
  `thread_local` was dynamically initialised: MSVC tested a TLS guard on each of the three registry trips an ask makes
  (take, release, deliver), and the bodies of `take` and `release` had grown past its inlining budget. The table now
  has only constant members (`constinit`), its directories are raw pointers allocated on the cold path, and the warm
  path is inline in `ask_take` and `ask_unregister`: a take resolves the owner's FIFO on the current core in one inline
  function -- the core selected, the directory grown and the page created on `[[unlikely]]` branches that call out of
  line -- and pops from it; a bound entry's release pushes into the FIFO its take recorded (below); everything rare
  (another core, a slot's first ask, a new page, a grown table, an exhausted generation) is out of line. Nothing of
  the contract moves: entries stay with their actor slot across
  reuse, record the exact incarnation that last held them, generations retire instead of wrapping, late responses are
  still consumed as obsolete, self-asks still work. Measured against 3.3.0 when the table became constant-initialised,
  on an i9-12900K (MSVC 19.51, `/arch:AVX2`, 3 physical copies a side, seeded order, 4 rounds, bootstrap 95 %): a
  request/reply round trip 47.0 -> 44.3 ns (a push/reply level at 25.8 ns), `Ask_RoundTrip_SameCore` -1.4 %,
  `Ask_Scatter<Any>/8` -4.4 %, `Ask_Scatter<All>/8` -1.1 %; on g++ 14 every ask cell level. With the one-step
  resolution, on an M4 Pro (Apple clang 21, unpinned, three physical copies a side): the Savina bank-transaction cell
  per transfer -0.7 % (spin) and -0.4 % (park) at one core, +1.4 % and +1.2 % at two, each overlapping 3.3.0.

- **An ask's release pushes its entry into the FIFO its slot recorded at the take instead of resolving the owner's
  directory again (Huly QB-1171).** `ask_table::release` re-did, on every ask, the walk `take` had just done -- the
  current-core compare, the directory, the band test, the page, the FIFO. `take` now records the FIFO it resolved in
  the ask's slot (`qb::detail::ask_slot::queue`, an opaque `void *`: the registry's types are private to `Actor.cpp`),
  and the release of a bound entry pushes straight into it; FIFO pages never move once created, so the address stays
  valid for the thread whichever core it serves when the ask ends. An unbound entry (no slot) walks the thread's core
  directories. The registry entry stays 16 bytes (a `static_assert`); `ask_slot` grows from 32 to 40 bytes on a 64-bit
  target, in every asking coroutine frame. Nothing of the contract moves: forged ids, double releases, exhausted
  generations, owners and late replies behave as before. Counted: the bound release in `ask_unregister` 87 -> 61
  instructions on Apple clang 21 / arm64, 20 fewer under g++ 14 (callgrind); measured on an M4 Pro (Apple clang 21,
  three physical copies a side, 8 seeded rounds), `BM_Ask_RoundTrip_SameCore` -3.1 %, the scatters level, and on x86
  (g++ and MSVC) neutral or better in every cell. Witnessed in `qb-core-test-unit-actor-id`: a bound entry released
  while the thread serves another core returns to its owner's FIFO, and the recorded FIFO outlives the registry
  growing under it.

- **The engine start reads the calling thread's affinity mask once, and asks a host that pins nothing for nothing
  (Huly QB-1111).** `Main::start()` reads `qb::detail::inherited_cpus()` once for every core and hands it to each
  core's thread through `CoreSpawnerParameter::inherited_cpus`; in 3.3.0 every core read the mask itself -- on Linux a
  `sched_getaffinity` and a walk of the whole 1 024-bit `cpu_set_t`, per core, per start, for one answer -- and the
  start warning of QB-1082 read it once more (`qb::detail::usable_cpus(std::span<unsigned const>)` is the overload it
  uses now; the no-argument form reads the mask and calls it). The three Linux walks of a `cpu_set_t` (the inherited
  mask, the caller's capture and its restoration) end at the mask's last CPU. On a host whose kernel implements no
  affinity policy -- Apple Silicon, where `CPU::ThreadPinningSupported()` probes `KERN_NOT_SUPPORTED` once --
  `qb::detail::pin_current_thread()` and `current_thread_affinity()` return without a call, where every core of every
  engine made a `thread_policy_set` Mach trap answered that way, and `start(false)` a `thread_policy_get` as well. The
  contract of QB-1081 / QB-1083 is unchanged (a default core takes the CPU of the mask at its position, an explicit
  CPU outside the mask is refused and named, the calling thread of `start(false)` gets its affinity back);
  `qb-core-test-system-core-affinity` passes as before. Measured on an M4 Pro (three physical copies a side, 8 rounds
  in a seeded order): the per-engine cost -- the intercept of the N-slope of `BM_Coroutine_SpawnThroughput` -- 7.53 ->
  5.54 us with the per-coroutine slope unchanged, the N = 100 cell -14.9 %, N = 1000 -4.3 %, N = 5000 and
  `BM_Engine_Lifecycle` level.

- **The character pipe formats integers in place and writes a char, a string or a view inline (Huly QB-1151).** In
  3.3.0 `pipe<char>::put(const U &)` formatted every integral value through `std::to_string` -- a temporary
  `std::string` built, formatted, copied and destroyed for each length, count and status written -- and `put<char>`,
  `put<std::string>` and `put<std::string_view>` were explicit specialisations defined out of line in qb-io, one call
  per byte or per string from every serializer. The generic `put` now formats an integral value with `std::to_chars`
  into a stack buffer (`bool` and floating-point values keep `std::to_string`), and the three specialisations are
  replaced by inline non-template overloads, no longer exported by qb-io: a template-id call such as
  `put<std::string>(s)` still compiles through the generic `put`, which forwards a char and anything convertible to a
  view to them. `put<unsigned char>`, `put<const char *>` and `put<pipe<char>>` stay as they were. Measured against
  3.3.0 while `allocate_back()` was still inline whole -- before the change of the `allocate_back()` entry above --,
  on an i9-12900K (3 physical copies a side, seeded order, 4 rounds, bootstrap 95 %): MSVC 19.51, an HTTP/1 response
  of qbm-http serialised 13 to 15 % faster (`Http1Serialize_FixedLengthResponse`; `HeaderBlock` -12 to -15 %), a
  qbm-redis reply put in a pipe 16 % (`ReplySerialize_PutInPipe`), a multi-bulk argument list 6 to 7 %,
  `BM_Pipe_PublishStylePut` 8 to 17 %; g++ 14, `BM_Pipe_PublishStylePut` 26 to 66 % faster and the HTTP/1 serializer
  3 to 9 %; instructions per 201-argument multi-bulk (callgrind), 57 710 -> 47 054.

- **A core parked on its mailbox times its wait without reading the time of day on Apple (Huly QB-1227).** A core
  with a latency and no io watcher parks on its mailbox's `std::condition_variable`, the wait capped by the latency and
  by its earliest request deadline. libc++ on Apple has no `pthread_cond_clockwait`: its `wait_for` -- and its
  `wait_until` of a `steady_clock` instant alike -- turns the wait into an absolute deadline of
  `system_clock::now()`, which libpthread turns back into a relative wait with its own reading of the time of day. In
  3.3.0 the park moved by whatever separated the two readings: a step of the time of day landing between them (well
  under a microsecond), or a process whose `system_clock::now()` is interposed by a time mock -- with it 5 s ahead, as
  `qb-core-test-system-delay-clock` injects, a 300 ms `ask` on a core with a 1 ms latency timed out 5.3 s in. A real
  step during a park did not move it: libpthread waits the relative time on the kernel's clock. The park now goes
  through `qb::detail::wait_for_monotonic` (`<qb/core/detail/monotonic_wait.h>`): on Apple
  `pthread_cond_timedwait_relative_np`, re-armed from `qb::mono_now()` after every wake; elsewhere the standard
  library's `wait_until` of an end at most a day after a fresh reading, re-armed the same way. A timeout of zero or less
  returns `pred()` at once, as `wait_for` does, and a timeout past the clock's range no longer overflows
  `now + timeout`; a core's park lasts a second at most (under Fixed). The park's cost is level: a mean park of 128.9
  against 128.9 us at a 100 us latency, 1186.2 against 1187.2 us at 1 ms (M4, a park on every pass). Witnessed in
  `qb-core-test-system-delay-clock` (`DelayClock.ACoreParkedOnItsMailboxWaitsOnTheMonotonicClock`, with the CPU the
  process burns as proof the core parked rather than spun) and `qb-core-test-unit-monotonic-wait`, the helper held to
  `wait_for`'s contract.

- **qb refuses at configure an OpenSSL its compile would fail on -- older than 3.0, LibreSSL, BoringSSL, AWS-LC --
  with the remedy (Huly QB-1213, QB-1262).** qb calls OpenSSL 3.0's EVP_MAC API (`crypto.h` declares deleters for
  `EVP_MAC`, `crypto.cpp` calls `EVP_MAC_fetch()`), and `find_package(OpenSSL)` asks no version -- asked one, a 1.1
  would be "OpenSSL not found", naming no minimum. In 3.3.0 an OpenSSL 1.1 or 1.0.2 whose headers, libssl and libcrypto
  agreed configured with SSL on and failed at the compile, far from its cause and with no remedy, and so did BoringSSL,
  whose `opensslv.h` carries no version. `_qb_check_openssl()` (`cmake/qbOpenSSL.cmake`) now stops the configure on
  every platform when either of two readings is below 3.0 -- the version FindOpenSSL reports, or the one the header
  itself says (`OPENSSL_VERSION_NUMBER`'s `0xMNN...`, a literal before 3.0), which answers where FindOpenSSL reports
  none or a newer one -- and on LibreSSL's marker, its API being OpenSSL 1.1's whatever its numbers say, naming each
  reading. Where FindOpenSSL reports no version, it reads `OPENSSL_VERSION_NUMBER`, `OPENSSL_VERSION_STR` and
  `OPENSSL_VERSION_MAJOR` in `opensslv.h` and in the files it includes with a relative quoted `#include`, two levels
  deep, comments removed first -- Node's installed `opensslv.h` is two levels from the one that carries its version --
  and refuses one in which none is found, naming the files read and the angle includes not followed (BoringSSL's
  `<openssl/base.h>`, or a wrapper's: the compiler's to find). A version found in an included file is held to 3.0 as
  `opensslv.h`'s own is, and BoringSSL's or AWS-LC's marker (`OPENSSL_IS_BORINGSSL`, `OPENSSL_IS_AWSLC`) in a file read
  refuses whatever version it says; AWS-LC's `opensslv.h` also keeps a 1.1 version under `#if 0`, which both readings
  take: refused for its age. A file of that chain that cannot be read, an include not there, an absolute one or one
  deeper than two levels decides nothing: the configure goes on, as before, and a warning names it. A refusal prints
  the remedy, the command on a line of its own that CMake prints unwrapped: another OpenSSL through `OPENSSL_ROOT_DIR`
  with this one's three cache entries removed -- on Windows `-U "LIB_EAY*" -U "SSL_EAY*"` for the two libraries,
  FindOpenSSL caching them there under those names -- in the same build directory, or `-DQB_WITH_SSL=OFF`. An error,
  not a build without TLS that nobody asked for. A refused OpenSSL leaves what the build directory had as it was, and
  so does the zlib its search found for a static one. Witnessed in `qb-io-test-unit-quic-openssl-verdict` (each
  refusal; the printed command taken from the output and run as printed on the refused build directory, finding an
  OpenSSL 3; OpenSSL 3's own header and Node's two-level wrapper passing) and `qb-io-test-unit-found-libraries`.
  `INSTALL.md`, `building.md`'s platform notes, `README.md`'s options table, `ssl_transport.md`,
  `cmake_dependencies.md` and `qb.llm.md` say the minimum.

- **qb's configure turns QUIC off for a libngtcp2 older than 1.16.0, the oldest its QUIC compiles with, and names the
  version it found (Huly QB-1284).** `quic.cpp` reads `ngtcp2_conn_info::pkt_lost`, which libngtcp2 1.16.0 added. In
  3.3.0 the configure enabled QUIC on any libngtcp2 it found, saying "Found libngtcp2 QUIC transport stack", and an
  older one failed in the compile of `quic.cpp`. Such a libngtcp2 now disables QUIC at configure with the reason --
  "libngtcp2 <version> (<its include directory>) is older than 1.16.0, the oldest qb's QUIC compiles with - QUIC support
  disabled. Install libngtcp2 1.16.0 or later, or set QB_WITH_QUIC=OFF" --, a warning, and a configure error under
  `QB_REQUIRE_FEATURES=ON`, with QUIC asked for or left automatic. A search that found headers older than the floor but
  not their OpenSSL helper names the version first -- installing the helper alone would not do -- where 3.3.0 said
  "libngtcp2 not found": a status line where QUIC is automatic, a warning (an error under `QB_REQUIRE_FEATURES=ON`)
  where `QB_WITH_QUIC=ON` -- read as absent, Ubuntu 24.04's 0.12.1 among them: with QUIC automatic the configure goes
  on, `QB_REQUIRE_FEATURES` or not, since such an install cannot build qb's QUIC at any version. One at or past the
  floor that lacks a part of it names what is missing and what to install for that part -- "libngtcp2 <version> (<its
  include directory>) was found without <the entries> -- install" its core library (libngtcp2), its OpenSSL helper
  (libngtcp2_crypto_ossl) or the header its crypto helpers share (ngtcp2/ngtcp2_crypto.h) -- Debian ships it in
  libngtcp2-dev -- where 3.3.0 said "libngtcp2 not found" too; a parent project's FindNgtcp2 that reports libngtcp2 not
  found with every entry qb reads set is named instead ("point that module ... at a complete libngtcp2"). A development
  snapshot of the floor's release (`1.16.0-DEV`, a version CMake alone reads as 1.16.0) is older than the floor: refused
  as a complete 1.15.0 is -- conservatively, since no snapshot says how late it is --; only `-DEV` marks a snapshot, and
  a distribution's revision (`1.16.0-1`) is the release. The version is read from `ngtcp2/version.h`, or from
  pkg-config, and a libngtcp2 found is said with it ("Found libngtcp2 QUIC transport stack: 1.23.0 (<its include
  directory>)"); one whose version neither gives is said so, the floor not checked. Witnessed in
  `qb-io-test-unit-quic-openssl-verdict` (a planted 1.15.0 refused, a planted 1.20.0 said; each missing part named with
  its remedy; a too-old one without its helper with QUIC automatic and asked for; a 1.16.0-DEV refused, a 1.16.0-1 and a
  1.17.0-DEV found). `INSTALL.md` says the minimum.

- **An installed qb whose consumer finds OpenSSL, or a libngtcp2, on another major than qb's reports qb not found, with
  the remedy (Huly QB-1256).** In 3.3.0 the generated `qbConfig.cmake` warned on an OpenSSL major other than qb's and
  went on -- a qb built against OpenSSL 3 then linked a libssl 4, across OpenSSL types in qb's public API (`SSL_CTX*` is
  in its signatures), and failed at link or at load, its cause scrolled away -- and compared nothing of libngtcp2, which
  on another OpenSSL major than the project's crashes at the first QUIC handshake. Both now set `qb_FOUND` false (under
  the name the consumer asked for) with the reason: the OpenSSL versions and paths, or both majors with each library,
  and a remedy on a line of its own, which CMake prints unwrapped -- this project's OpenSSL entries removed with
  `OPENSSL_ROOT_DIR` at an OpenSSL of qb's major (`LIB_EAY*` and `SSL_EAY*` on Windows), or, where libngtcp2 is the side
  off qb's major, its five entries removed with `Ngtcp2_ROOT` at one built against it; or a rebuild. Only OpenSSL's
  major is compared: a newer OpenSSL minor of qb's passes in silence. This project's OpenSSL libraries read off qb's
  major where its headers are on it are the same boundary and report qb not found too -- on Darwin and Linux, where a
  library's file name carries its release's major, and on Windows, where OpenSSL names its DLLs by it; on another system
  the readings are compared with each other alone, and a conflict prints both sides' remedies. `Ngtcp2_ROOT` reaches the
  search whatever the consumer's minimum: `qbConfig.cmake` sets CMP0074 in its own policy scope. The consumer's module
  path is restored and `qbConfig.cmake`'s own variables unset; the records of its searches stay in the cache. Witnessed
  in `qb-io-test-unit-installed-quic-openssl`: each report, a found qb where nothing differs (a newer minor included),
  and a consumer project that takes each printed command from the output and runs it as printed on the build directory
  the report stopped -- it finds what it names, and qb. `INSTALL.md`, `quic_transport.md` and `qb.llm.md` say so.

- **An installed qb with QUIC reports itself not found beside a libngtcp2 of an older minor than the release it was
  built against, or of another libngtcp2 major, with the remedy (Huly QB-1284).** The generated `qbConfig.cmake`
  records the libngtcp2 release qb was built against and compares the one the consumer's FindNgtcp2 reads, by major,
  then by minor within that major -- not by patch: the version arms of `quic.cpp` select on minor releases, so a qb
  built against 1.22.1 calls nothing a 1.22.0 lacks, and is found beside it --: within one major libngtcp2 runs a
  binary built against an older release of itself, not a newer one -- a qb built against 1.23.0 calls functions
  1.23.0 added --, and across a major nothing is promised (a new major may drop what the last one deprecated); where
  no release was recorded, the 1.16.0 floor stands in, any major. In 3.3.0 the installed config re-ran
  `find_dependency(Ngtcp2)` and compared no version: an older libngtcp2 failed at the consumer's link or at load -- or,
  by ngtcp2's sources, at its first QUIC connection --, the cause nowhere in its configure. A development snapshot
  (`X.Y.Z-DEV`) counts as older than the release it precedes, as at qb's own configure; a distribution's revision
  (`1.22.0-1`) is the release; a leading `v` is read past. The reason names both versions and the libngtcp2 found; the
  remedy -- its command on a line of its own -- points `Ngtcp2_ROOT` at a libngtcp2 of that release's minor or later
  within its major (1.22.0 or later within major 1 for a qb built against 1.22.1), its five cached entries removed,
  and offers a rebuild of qb against the one found where qb's configure would accept it; when the consumer's own
  FindNgtcp2 told the version, the remedy names that module. A libngtcp2 whose version nothing tells, or that is no
  release number, is said in a status line and not compared. The OpenSSL-major report's libngtcp2 remedy names the
  release needed too. Witnessed in `qb-io-test-unit-installed-quic-openssl` (an older minor, another major either way,
  snapshots, a distribution's revision, a leading `v`, an untold version, a consumer's own FindNgtcp2, a prefix that
  recorded only the floor or nothing; a consumer project, on POSIX, that runs the printed remedy). `INSTALL.md`,
  `quic_transport.md` and `qb.llm.md` say so.

- **A qb test binary of which no case ran -- every case skipped itself, or, asked for every case, it had none -- exits
  75, and its ctest entry reads Skipped, where it read Passed (Huly QB-1284).** ctest counts an entry Passed when its
  binary exits 0, and a GoogleTest binary whose every case skipped itself exits 0: in 3.3.0 such an entry read Passed
  and proved nothing, unless it was registered `REQUIRES live` and its output held
  `QBM_INTEGRATION_SKIP_DAEMON_UNREACHABLE`: 3.3.0's `qb_add_test()` set that phrase as the entry's
  `SKIP_REGULAR_EXPRESSION`, and CTest reads an entry whose output matches it as Skipped whatever its exit code -- one
  whose cases ran and passed, one with a failed case among them. `qb_add_test()` sets no skip expression now: a
  `REQUIRES live` entry is read by its exit code like every other, Skipped when no case of it ran, Failed when one
  failed, Passed otherwise. For a module or a project that registers a live test through `qb_add_test()` or
  `qb_register_module_test()`, a binary that prints the phrase while a case of it ran reads Passed, or Failed, where
  3.3.0 read it Skipped; one whose daemon is unreachable skips every case and reads Skipped as it did. Every
  binary `qb_add_test()` builds -- qb's own, and a module's through `qb_register_module_test()` -- now links
  `qb-test-main`, an archive whose `main()` takes the place of `gtest_main`'s. It returns
  `QB_TEST_NO_CASE_RAN_EXIT_CODE` (75) when no case ran and none failed -- every case the binary was asked to run
  skipped itself, or it had none to run (below) --, and prints a line that says so; otherwise what `RUN_ALL_TESTS()`
  returned. Each entry sets that code as its `SKIP_RETURN_CODE`: ctest reports it Skipped, by name. A process that fails
  after its cases -- a static destructor or an exit handler that ends it, a sanitizer that sets its own exit code at
  exit, a crash -- exits otherwise and stays Failed. A binary asked for every case -- no filter, no shard, as ctest runs
  an entry -- that had none to run exits with the same code: none registered (every case compiled out by a condition its
  build made false) or every one `DISABLED_`. A part asked for that holds no case -- a filter that matches none
  (`--gtest_filter`, `GTEST_FILTER`, `TESTBRIDGE_TEST_ONLY`), an empty shard (`GTEST_TOTAL_SHARDS` above 1) --,
  `--gtest_list_tests` and `--help` exit 0 as before: a caller that selects cases or asks for a list reads GoogleTest's
  own answer. A test whose own unit defines `main()` keeps it, the archive's member never pulled, and can return
  `qb::test::no_case_ran_or(RUN_ALL_TESTS())` itself (`tests/shared/qb_test_no_case_ran.h`, on its include path through
  `qb-test-main`). One that returns `RUN_ALL_TESTS()` as it is exits 0 when every case skipped, under GoogleTest's
  summary of a run of which no case passed (`[  PASSED  ] 0 tests.`): every entry appends that line to its
  `FAIL_REGULAR_EXPRESSION`, so such an entry reads Failed, never Passed -- and Skipped when the binary exits 75 under
  the same line, since CTest reads the skip code first. The expression matches any line an entry prints, its own as
  well as GoogleTest's: a test that passes and prints that line reads Failed, and an entry registered with a filter
  that matches no case would too; `WILL_FAIL` turns a match into Passed. `qb_add_test()` registers no filter and sets
  no `WILL_FAIL`. Witnessed in `qb-io-test-unit-no-case-ran`: every case skipped, none registered, every one disabled,
  one case passed or failed, an exit code or an abort after the cases, a filter that matches none (given and from the
  environment), an empty shard and one shard of one, the list of the cases, the help, a binary with its own `main()`,
  and a qb entry's `SKIP_RETURN_CODE`.

- **A qb test binary that counts allocations or makes one fail replaces all twenty global allocation functions,
  through one header (Huly QB-1284).** `tests/shared/qb_test_global_allocation.h` -- on the include path of every
  test `qb_add_test()` builds, qb's own and a module's, through `qb-test-main` -- defines the plain, array, nothrow and
  aligned forms of `operator new` and every `operator delete` beside them, each block given back to the allocator
  that made it, and shows every allocation first to the binary's `qb::test::global_allocation::admit(size)`, which
  counts it or refuses it: std::bad_alloc out of a throwing form, nullptr out of a nothrow one. A form a binary left
  out stayed a sanitizer runtime's: GoogleTest's `stable_sort()` takes its buffer with the nothrow `new` and gives it
  back with the sized `delete`, an alloc-dealloc mismatch under AddressSanitizer when only one of the two is
  replaced, and where a runtime defines every form strong -- clang's Thread-, Memory- and DataFlowSanitizer and its
  LeakSanitizer alone, off Apple -- a binary that defines any of them does not link, and the build of the whole suite
  stops there. Under those runtimes the header defines none and `qb::test::global_allocation::replaced` is false:
  `qb-io-test-unit-uuid-codec` skips its allocation count by name and runs its other cases, the core string test
  asserts no bound, and the binaries every case of which needs the replacement are not registered, as before. The
  five binaries of qb that replace the functions take the header -- the uuid codec, the core string test, uri-alloc,
  close-after-peer-alloc and quic-native-alloc-failure --, so the string test counts array and aligned allocations
  too and quic-native-alloc-failure's sweeps fail an aligned allocation as any other.
  `qb-io-test-unit-global-allocation` holds the header to its twenty forms, to the size each allocation asks for, to
  the alignment of the aligned ones and to the standard library's own allocations.

- **A test weighs what an object holds through the header that replaces the global allocation functions (Huly
  QB-1280).** A binary that defines `QB_TEST_GLOBAL_ALLOCATION_LIVE` before it includes
  `tests/shared/qb_test_global_allocation.h` reads `qb::test::global_allocation::live()`: the octets of every block
  the program holds, each at what its allocator gave it, whichever thread made it. A binary that does not measures no
  block. Held by `qb-io-test-unit-global-allocation`: a block of each of the eight allocating forms is counted while it
  is held and no longer once it is given back, and a refused allocation is not counted.

- **A `CoroutineScheduler` destroys the coroutines it owns when it is destroyed, and abandons them only in the
  orders where it cannot (Huly QB-1246).** Each spawned root goes with its chain down to the awaiter parked on a
  watcher, whose destructor stops it, then the frames queued and the frames completed, sixteen passes at most. It is
  what `~listener`, `reset_coro_scheduler()`, `recycle()` and a `VirtualCore`'s teardown already did. In 3.3.0 a
  scheduler owned directly abandoned its parked coroutines instead: 20 of 21 awaiter families leaked, the 21st (a root
  parked on a mutex) ran on after its owner, and the tally counted frames the scheduler did not own while it missed
  every root parked on an awaiter that registers nothing. It now abandons -- destroying nothing, parked, queued and
  completed frames alike -- when it is destroyed after its thread's `listener::current` (static storage, a
  thread_local built before the listener), on another thread than the one that built it, from inside one of its own
  coroutines, or still owns coroutines after the sixteenth pass (those only). The WARNING line on stderr names the
  order, and `abandoned_coroutine_frames_total()` -- the name is kept -- counts the coroutines the scheduler owned and
  could not destroy, a root once whatever it awaits. `report_abandoned_coroutine_frames()` takes the order as a third
  argument (`coroutine_abandon_reason`). `recycle()` and `destroy_all_suspended()` do nothing in those orders.
  Witnessed in `qb-io-test-unit-scheduler-teardown-orders`, each order in a child process, and
  `qb-io-test-unit-scheduler-abandoned-frames`.

- **`std::exit()` from inside a coroutine destroys no coroutine (Huly QB-1246).** `exit()` in a coroutine body ends
  the thread's listener from inside one of its scheduler's coroutines. In 3.3.0 the teardown destroyed every coroutine
  the scheduler owned, the one that was executing included: a heap-use-after-free in `~channel`, or the executing
  frame's locals destroyed under it. The scheduler now abandons them all and says `FROM INSIDE one of its own
  coroutines`: no coroutine local is destroyed, the exiting coroutine's or another's, as for `exit()` in a nested
  call. It holds under a `run_ready()` drain and where qb-core resumes a coroutine inline -- an `ask` reply and an
  actor's `onInit()`, both marked for the time of the resume (+9 instructions per `ask` reply, callgrind, g++ 14 at
  -O3: +0.5 % to +0.7 % of a same-core round trip). No coroutine is RESUMED either: the passes the listener's teardown
  runs to let its watchers go pump the loop alone while that mark is set -- in 3.3.0 a whole pass resumed the
  coroutines queued behind the exiting one, and each that finished destroyed its locals in the middle of the exit. A
  coroutine resumed by hand from user code is not seen.

- **After a thread's `listener::current` is destroyed, what reaches it is dropped, answered "nothing" or stopped on
  one named line (Huly QB-1246).** The destructors of objects with static storage, and of thread_locals built before
  the listener, run after it. A per-thread record that outlives the listener now decides, for every member. A
  hand-over is dropped: a wake, a module's completion, a completed frame, a cleanup, `defer()`, the registration an io
  object releases. A query answers "nothing". A request that needs the loop or the scheduler -- a coroutine resumed
  there that suspends, yields or spawns, `coro_scheduler()`, `listener::current.loop()`, `registerEvent()` (a new io
  object, an `async::callback`), `arm_wake()`, `run_once_for()`, the free `async::run()` family -- stops the process
  on `qb: <request> was requested after that thread's event loop (listener::current) was destroyed -- nothing can run
  on that thread any more`. In 3.3.0 these read the destroyed listener and its freed loop: SIGSEGV in
  `ev_now_update`, `0xC0000005` on Windows, or a scheduler rebuilt inside the destroyed object. `run()`, `has_work()`
  and `nb_invoked_event()` carry no test, since a core calls them on every pass; in an AddressSanitizer build the
  thread's listener is poisoned once its destructor has completed, so a late touch of them is reported. Witnessed in
  `qb-io-test-unit-listener-after-loop`.

- **`listener::current` builds its event loop on the first use that needs one (Huly QB-1246).** MSVC constructs
  every thread_local of a module at each thread's start: in 3.3.0 every thread of a Windows process built a
  `listener::current` -- an event loop, its wepoll port, a 200 µs calibration of the CPU counter -- whether it used qb
  or not. The thread's listener is now constructed without its loop, and builds it when an event is registered, a
  coroutine sleeps or waits on a socket, or `loop()`, `arm_wake()`, `run_once_for()`, `backend()`,
  `set_io_poll_interval()` or `set_dispatch_timing()` is called. A thread that uses nothing of qb builds no loop, on any
  platform. `has_work()`, `run()`, `defer()` and `clear()` need none, and ask nothing about the loop's existence: the
  counters they read answer zero until it exists. `listener::current` is still a static data member, and a `listener`
  built by hand still builds its loop in its constructor. A loop that cannot be created still throws `ev::bad_loop`,
  from the member that needed it; from a `noexcept` one -- `backend()`, `set_io_poll_interval()`,
  `set_dispatch_timing()`, qb-core's `ask` -- that is `std::terminate()`. Callgrind, g++ 14 at -O3, the calibration's
  spin left out: a thread that only asks its listener whether it has work costs 17 820 instructions less (the loop it
  no longer builds), a thread that uses nothing of qb costs what it did, and the first use that needs the loop costs
  about 800 more.

- **The thread's record is the fast path to its scheduler and its loop (Huly QB-1246).** `coro_scheduler()`,
  `sleep()`, the `wait_*()` family, the timed channel operations, the timeouts and `ask` read them on that record
  instead of going through the thread_local listener and its initialisation guard. Callgrind, g++ 14 at -O3, before
  -> after: `coro_scheduler()` 40 -> 20 instructions, a `sleep()` awaiter built 76 -> 63, a yield 282 -> 234,
  `SpawnImmediate/1000` -12.6 %, `SendForAfterRecvForHistory/1024` -7.6 %, `TimedOpsWonEarly/512` -5.0 %,
  `SpawnThroughput/1000` -2.3 %, `SelectFanIn/256` -1.6 %; a core's pass is unchanged (`run()` 56, `has_work()` 49).
  `flat_ptr_set::insert()` and `erase()` are forced inline on GCC and Clang for it. What costs more: a scheduler's own
  life +36 instructions (+57 with a spawn), a loop destroyed +493 and 31 per watcher still on it (teardown only),
  `ChildTokenChurn/1024` +0.35 %.

- **An io object, a timer and an `async::callback()` reach their thread's listener through its record (Huly
  QB-1284).** `io::async::base` named `listener::current` to register its watcher: a thread_local with a constructor,
  so every use of the name asks whether it was built, and each member read builds its address again. Once the
  listener is built the thread's record holds its address, and it is taken there; before, it is named, which builds
  it. After the thread's loop is gone that address is the one the name gives, and a registration still stops the
  process on its named line (`qb-io-test-unit-listener-after-loop`). One `async::callback(fn, d)` armed,
  single-stepped on Linux arm64 with the clock left out, is 224 instructions where 3.3.0 ran 226 (g++ 14) and 206
  where it ran 210 (clang 22), the refusal and the lazy loop's test included.

- **`listener::release()` is how an io object gives its registration back (Huly QB-1246).** In 3.3.0
  `io::async::base`, the QUIC endpoint and the tcp connector called `listener::current.unregisterEvent()`, which read
  the listener before it looked at the wrapper. `listener::release()`, static, frees a wrapper `clear()` detached
  without reaching a listener -- its owner may be destroyed after the listener that held it -- and unregisters any
  other from the thread's listener; qb's io objects call it. `unregisterEvent()` reads the wrapper's flag first too.

- **`~listener` ends with nothing registered and no scheduler (Huly QB-1246).** In 3.3.0 it ran `clear()`, then
  destroyed the scheduler's coroutines, once: what those destructions registered -- an `async::callback` posted by a
  coroutine local's destructor -- stayed on a loop about to be destroyed, never destroyed, its descriptor held until
  the process ended. It now repeats both, sixteen passes at most, and the scheduler is destroyed while it is still the
  listener's, so what its coroutines' destructors spawn or wake is destroyed with it.

- **qev: `ev_loop_destroy` detaches every watcher still started on the loop (Huly QB-1246).** The event loop qb embeds
  (`src/qb/ev`) is the standalone qev's. A watcher left on a destroyed loop reads inactive and not pending, a late stop
  returns at once, and a signal the loop watched is back to its default action once no watcher is left on it. The loop
  now writes to those watchers, so a raw watcher that is started when its loop is destroyed must still be allocated
  then: free it after the loop, or stop it first.

- **What qb-io reads of OpenSSL's error strings after OpenSSL's own teardown is qb's text, never freed memory (Huly
  QB-1284).** OpenSSL 3 frees its error strings and their lock in its teardown (`OPENSSL_cleanup()`): a reader that
  runs after it -- a static the application built before qb-io's initializer, destroyed after OpenSSL's exit handler
  -- read what was freed. `ssl::socket::get_last_ssl_error_string()`, which in 3.3.0 read OpenSSL's string whatever
  OpenSSL's state, the "qb.ssl" category's `message()` and `tls_failure_message()` ask OpenSSL whether its strings are
  there before they read one -- `OPENSSL_init_crypto()`, which fails once the library is deinitialized, as its manual
  says (3.5 and 4.1) --; when they are not, `get_last_ssl_error_string()` answers "OpenSSL is torn down: no error
  string" and a "qb.ssl" message is `"qb.ssl error <code>"`, also the text of a code OpenSSL has no reason for. What
  each major does: OpenSSL 3 frees the strings at an `OPENSSL_cleanup()` the application calls and in its exit
  handler; OpenSSL 4 keeps them through a cleanup, which only asks for the deinitialization, and frees them in its
  library destructor after exit, only when a cleanup asked for it. The reader registers nothing with OpenSSL: no
  `OPENSSL_atexit()` handler, which on OpenSSL 3 keeps a module loaded with `dlopen()` in memory for good. An
  `ssl::Context` registers one ex-data index with OpenSSL for the life of the process, as in 3.3.0: unloading an image
  that built one stays unsupported (`readme/7_reference/building.md`). `X509_verify_cert_error_string()` takes no lock
  and needs no guard. Witnessed in `qb-io-test-system-tls-message-static-exit`: a static destroyed at exit reads both
  categories and a socket's record, and a message asked after an explicit `OPENSSL_cleanup()` follows what OpenSSL
  says of its strings (qb's text on 3, OpenSSL's reason on 4).

- **With clang 21 or later the configure says that `undefined` in `QB_SANITIZE` has no `vptr` check, and qb's `sanitize`
  preset asks for it by name (Huly QB-1284).** clang's `undefined` group held `vptr` through clang 20, and clang 21 took
  it out: the same `QB_SANITIZE=address,undefined` -- 3.3.0's `sanitize` preset, `QB_DEBUG_MEMORY` -- checked less from
  one clang to the next and said nothing, and clang 22 puts no check, under `undefined` alone, on the kind of cast clang 19
  reported in qb's constructors (under Fixed). The configure now says so in one status line, when the compiler is clang
  21 or later for a target that is not of the MSVC ABI and the list names `undefined` without `vptr`. The options qb
  gives its targets are 3.3.0's: the sanitizers the list names, and no other. `QB_SANITIZE=address,undefined,vptr` asks
  for the check, as in 3.3.0, and is then asked of your own programs too: on an ELF system clang links that check's
  runtime into a program only when the program's own link line names `vptr`, and a program linked with
  `-fsanitize=address,undefined` over a qb built with it stops at `__ubsan_vptr_type_cache`. clang refuses the check by
  name for a target of the MSVC ABI, beside `-fno-rtti` and beside `-fsanitize-minimal-runtime`. g++ keeps `vptr` in its
  group, and asks nothing more of the program. The preset names `address,undefined,vptr`, so `cmake --preset sanitize`
  checks what qb's sanitize lane checks: the lane takes its list from the preset, and holds it. Once the tree is built,
  `scripts/check-sanitizer-lines.py` reads the commands the objects and the programs come from, asks clang what each comes
  to (`-###`, so that a response file, an `-Xarch_` and the last of two options count as clang counts them), and fails on
  one that has not the three checks, that recovers from a report or traps in its place, or that reads an ignore list.
  `scripts/check-sanitizer-gtest-provenance.py` compares the GoogleTest sources those objects were compiled from with the
  pinned tag's. A tree configured with `QB_SANITIZE` has one more test for each rule its sanitizers report --
  `qb-core-test-unit-sanitizer-report-*`: a program that breaks the rule, which its report has to end --, and
  `scripts/check-sanitizer-run.py` reads what the lane's ctest wrote: every test of the tree is in it, none disabled and
  none failed, as many ran as a floor asks, and those programs were ended by a signal, which no property of a test and no
  exit code given to the runtime can pass. The thread lane is held the same way with `thread`, and
  `scripts/check-sanitizer-selftest.py` plants each way out in a small project, under both lists. The lane also runs
  `tests/core/unit/build-contracts/sanitize-consumer`: a small project over the module, whose programs -- an executable,
  one behind the project's own shared library, one that opens a plugin -- link and run with the project's sanitizers
  alone, over a static and a shared library of qb's, and over a static one without RTTI, with the minimal runtime and
  with a trap; with `vptr` named for qb and not for the project, each of the three wants for `__ubsan_vptr_type_cache`,
  at its link or as it opens the plugin, which is the control.

- **A QUIC send costs 279 instructions where 3.3.0 spent 201 (g++ 14, x86-64), and what it pays above 3.3.0 is what
  the rules of this cycle read (Huly QB-1283, QB-1284).** The protections added since 3.3.0 had put a `send_stream_data()` made outside
  every handler at 571 instructions -- counted on an endpoint over a backend that does nothing and hands one batch of 64
  events a `poll()` (g++ 14, x86-64, callgrind; nothing timed). What no rule asks of a send that tells no event and has
  no close left to tell is gone from that path: the six frames it linked and unlinked are one pointer set and cleared --
  the frames the endpoint's own functions hold on a stack share the mark of the outermost one, a frame the program
  builds keeps its node --, the event drain opens no second call scope, the drains' guards end in line and settle a
  failure out of line, the batch is the drain's own and no member, the timer is armed in line, nothing is flushed when
  nothing waits to be written, and what the read order and the closes left to a later pass add to the drains -- the
  write of what a read owes, a close told under its count, a failed event drain's packet drain -- is out of line. Of the
  78 that remain, 31 are the frame of the call -- its mark set and cleared, and read wherever code of the program may
  have run --, since an endpoint destroyed under one of its frames is refused before it is read; 15 are the call's
  scope, since what a dispatch under a call throws is held and goes on from the outermost call; and the rest are the
  tests those rules read on every drain: the closes a restart kept, the backend read again after code of the program
  ran, the socket still open before the timer is armed, a told client's deadline and a failed drain's backoff, the
  streaks of failed drains, whether a pass told something -- a packet drain follows it -- and `event::drained`.
  `after_dispatch_events()` is called after every drain, an empty one included, as in 3.3.0. A send made under a handler
  costs 207 against 170; an acknowledgement told by `poll()` 85 against 65, a stream's data told 520 against 503 -- of
  which 2.6 an event are the packet drain that follows a batch and the events asked once more after it (the read order,
  below). Those are g++ 14 x86-64 figures, counted before the four changes this paragraph ends with, and the gap is
  not the same on another toolchain. On arm64 (macOS, retired instructions, the batch's construction left out) four
  more changes pay each rule once: the call's own operation of the backend is in line (`act_on_backend()`, which
  clang left out of line), `stats()` reads the backend when it is called instead of a copy every drain took (Changed,
  above), an event of a batch reads one flag for what a handler's work can move -- the epoch, a failed transport, a
  closed endpoint -- where it read the three, its kind one switch, and a call made under another call of the endpoint
  -- a flush's send, a handler's send -- counts nothing, holds nothing and reads nothing at its end: the outermost
  call does, once. A send costs 301 against 3.3.0's 247 on Apple clang 21 (397 before them) and 274 against 232 on
  g++ 16 (325), a send made under a handler 198 against 187 and 177 against 168, an acknowledgement told 53 against 42
  and 47 against 44 an event, a stream's data told 195 against 179 and 196 against 186. Through qb's registry of stream
  sessions (`io_handler`, under `quic::server`) no frame is linked any more --
  it takes the endpoint's own --, a data event's hand-over with nothing to deliver is answered in line -- a session
  disposed of is handed over the full way, whatever its `is_connected()` says --, its session is held across the
  hand-over only when it has something to hand over, its protocol is asked first whether it goes on, and neither a data
  event's admission nor a credit opens a call of the endpoint under the drain's own -- a credit there still asks the
  drain for its events again, as it always did --: a session's flush costs 507 against 950 before, a stream's data fed
  to its session 930 against 1 300; 3.3.0 spent 219 and 809 there (g++ 14, x86-64; on arm64 a session's publish and
  flush 507 against 321 on Apple clang 21 and 479 against 267 on g++ 16, a stream's data fed to its session 579 against
  479 and 652 against 517), and what remains above it is the endpoint's, as
  above, and the registry's own work of this cycle -- its frames, the hold of a session across a hand-over that runs the
  program's code, its checks of a stream's end, of the sessions taken out of it and of the transport, and the server's
  settlement after each drain. `sizeof(endpoint)` is 736 bytes where 3.3.0's was 520 (Apple clang 21, arm64) -- the
  state those rules keep --; `call_scope`, `handler_frame` and every signature are as
  they were.

- **A QUIC read tells its events before it writes, and one packet drain follows each batch (Huly QB-1284).** The
  endpoint's read drained its packets before it told the events it had read: what the library had to write by then -- an
  acknowledgement alone, due at every second packet -- left before the handlers, the answer a handler sent next carried
  none, and it waited behind that acknowledgement at the library's pacer, sometimes past the loop's pass. A read now
  tells its events first and drains its packets once after them; a packet drain follows each pass of events that told
  something, whether or not a handler sent -- the first of a call asks for the events once more --; a call -- `poll()`,
  a send, a credit, the timer -- still drains its packets first, and so does a read that follows a packet drain that
  failed, or one made under a drain already running. A send still leaves where it is made. Counted on a loopback echo of
  32 bytes (g++ 14, ngtcp2 1.22.1; nothing timed): while the library's acknowledgement delay -- min(`max_ack_delay`,
  smoothed RTT / 8) -- is longer than the time to answer, as on a real path, the server writes 1.07 datagrams an answer
  where it wrote 1.52, and no answer leaves after the pass where 22 in 100 did; once that delay has fallen under the
  time to answer -- a loopback's own RTT, 13 microseconds -- it writes 1.98 where it wrote 1.82: the answer leaves
  sooner, before the acknowledgement is due, and the library writes that acknowledgement alone after it. What a program
  sees change:
  - a handler of a read's events runs before that read's own packets are written -- its acknowledgements, the
    CONNECTION_CLOSE a fatal read queued --: the first packet drain after it writes them -- a send, a `poll()`, a
    reset, a stop or a DATAGRAM a handler makes --, at the latest the one after the batch's handlers, and nothing
    closes the socket or takes the backend away before them: a close, a class's own failure of its transport
    (`fail_transport()`), a start (`connect()`, `listen()` after a close) or a backend put in place (`set_backend()`)
    made from one of them writes them first, over a backend `set_backend()` handed over too -- on a live endpoint as
    the old backend's last write: a datagram the system refuses there is dropped, never a failure of the transport the
    new backend starts on, and the old generation's end is not told --; a `connected` the read
    completes is told once what the library gives of them is written, in both roles -- the handshake's last flight,
    unless the library's pacer holds it for a later pass, as in 3.3.0 --: one datagram more a connection than at the
    batch's end;
  - `stats()` read in a handler of a read's events counts what the read received, not yet what it writes;
  - under a write budget (`udp_tx_batch_size`), a turn that tells events flushes twice;
  - an event a client read before the write that fails its transport is told, then that close: it was dropped;
  - a backend whose `drain_events()` never comes back empty is told one batch more in a call -- two in a read, whose
    own packets ask once more -- and the call returns: from there a pass repeats only when a handler or a credit asks,
    as before.

  What the rule costs, in instructions (callgrind over a backend that does nothing, g++ 14.2 | clang 19.1.7; nothing
  timed). A call that tells one event outside a read -- `poll()`, the timer's pass -- runs 139 | 143 more than in 3.3.0
  (602 | 605 against 463 | 462): the packet drain after the pass that told, 102 | 103, and the pass after it, 50 | 50.
  For those a program gets, before the call returns, what its handlers left the backend to write written, the timer
  set at the backend's deadline as the handlers left it, and what that write queued told; 3.3.0 gave none of the three
  before the next drain. Those two aside, the same call runs 13 | 10 instructions fewer than in 3.3.0. A read does not pay them:
  its packets are owed from the read on, so its packet drain is 3.3.0's own, made after the handlers. A read that
  tells one event runs 101 | 109 more than in 3.3.0 (1562 | 1509 against 1461 | 1400), of which 45 | 51 are the UDP
  socket's own for the datagram written and the one read, and about 50 the pass that follows the read's packet drain.

- **A read or a write on a TLS socket no longer empties an OpenSSL error queue that holds nothing (Huly QB-1284).**
  `SSL_get_error()` needs that queue, which every session of the thread shares, empty before the call it judges:
  `ssl::socket` emptied it before each one, sixteen slots every time. It now asks first, and empties it when an earlier
  call of the thread left something there. What a read or a write answers is unchanged. On x86-64 with g++ 14 and
  OpenSSL 3.5, a message of an echo over two `io<>` takes 25 801 instructions where 3.3.0 took 29 030, and a read that
  finds nothing 1 407 where it took 2 085. Cases: `SslErrorQueue` (`qb-io-test-system-ssl-context-handshake`).

- **The copies of a `qb::io::ssl::Context` share its error text (Huly QB-1284).** It was a `std::string` that each copy
  allocated again: copying a context that carries an error now asks for no memory. The layout of `ssl::Context` changes,
  and that of `ssl::listener`, which holds one: a program is compiled again, as with every version of qb
  (`VERSIONING.md`). `error()` answers the same text.

### Fixed

- **Compression serves an object made before `main` (Huly QB-1284).** Linked with qb's static library, a program that asked
  for an algorithm from an object at namespace scope found none: `algorithm::supported("gzip")` was false and
  `make_compressor("gzip")` null, and HTTP compression options made there kept an empty list and never compressed. One that
  compressed in a destructor at exit read a table already destroyed. 3.3.0 does the same. The tables are built on first use
  now, and last until the process ends.
- **A `qb::batcher` whose `add()` threw still flushes on its window (Huly QB-1284).** The first `add()` of a batch starts the
  window's timer. Refused the memory for it, `add()` threw `std::bad_alloc` with the item buffered and the timer noted as
  running: what was added next waited for the count, or for ever, in 3.3.0 too. An `add()` that throws now leaves the
  batcher as it was: the item is not buffered, and the next one starts the window.
- **An `on_flush` may end its `qb::batcher` (Huly QB-1284).** A batcher per key, erased from its map as it flushes, freed
  the callable while it ran when the flush came from `add()` or `flush()`: what it read of its captures after that was
  freed memory, in 3.3.0 too. The batcher's state now lasts until the callable has returned, as it did for a flush of the
  time window.
- **Under g++ 13, a `char const *` on the left of a `qb::string` is compared (Huly QB-1284).** `text == name` and
  `text != name` called themselves without end and never returned, in 3.3.0 too: C++20 lets the compiler turn a comparison
  round, and g++ 13 turned the one inside the operator back into the operator. An array on the left, a pointer on the
  right and the other compilers were not concerned.
- **`pipe<char>::put(data, size)`, `write(data, size)` and `str()` throw when they are refused memory (Huly QB-1284).**
  They were `noexcept` and ask for it: refused, the program ended, in 3.3.0 too. `std::bad_alloc` reaches the caller, and
  the pipe holds what it held.
- **`set_suspension_tracking(true)` works in a Debug build of clang-cl, and may be refused its memory with Microsoft's
  library (Huly QB-1284).** Under clang-cl without optimisation (`/Od`) it returned `false`, or the program ended at
  the next coroutine that waited, in 3.3.0 too: clang 22 for Windows then reads what a coroutine returns before it is
  written, when its promise declares `get_return_object_on_allocation_failure()`. qb's recorder no longer declares it.
  With Microsoft's library the tables of the tracking ask for memory as they are made: refused there, the program
  ended, in `spawn(name, ...)` too, whatever the compiler. Now `set_suspension_tracking(true)` answers `false`,
  tracking stays off and the same call may be made again, and `spawn(name, ...)` runs the coroutine without its name.
  If a coroutine type of your own declares that function, remove it, and let its `operator new` throw.
- **Waking a coroutine asks for no memory it can be refused (Huly QB-1292).** The wake of a coroutine -- a timer, a reply, a
  channel -- queued it in storage that could have to grow at that moment. Refused, the program ended, or the coroutine was
  marked as queued and never resumed, and the loop did not sleep again; in 3.3.0 too. The place of a wake is now taken with
  the coroutine: `std::bad_alloc` is thrown where the coroutine is made, by `spawn()`, which leaves the task with its
  caller, or, for a coroutine type of the program, at its first `co_await` that can wait. A place costs 32 bytes on a 64-bit
  build, in blocks that double, given back once the queue itself has grown that far; a coroutine whose frame comes from the
  pool costs nothing more. One whose frame comes from the system pays for its place: 374 instructions then 390 for a
  coroutine spawned among 1000, 499 then 521 among 5000 (clang 19, x86-64). The end of a spawned coroutine, which
  could be refused memory too, asks for none; a frame of the program's own type handed to `defer_frame_destruction()` is
  destroyed after the spawned ones of the same pass, no longer among them, and one that waits gives it its place where
  the memory of a longer list is refused. A `co_await` whose registration is refused throws before anything is
  armed. The place is taken on the thread that makes the coroutine: a task made on one thread and spawned on another
  has none where it runs.
- **A coroutine type of the program may be destroyed at any moment of a wait, its wake queued too (Huly QB-1292).** A wait
  of qb wakes its coroutine by queuing it, and the loop resumes it later. Destroyed in between -- by the code that
  cancelled it, by another coroutine of the same pass --, a `task` leaves the queue; a coroutine of another type stayed
  there and the loop resumed freed memory, whatever it waited on: a timer, a lock, a channel, `when_all`, a connect, an
  `ask`; in 3.3.0 too. The wait now takes back the wake it queued. Witnessed in `qb-io-test-system-queued-wake-teardown`
  and `qb-core-test-system-queued-wake-ask`.
- **A wait that has ended takes no wake but its own (Huly QB-1292).** A coroutine that kept a timer, socket,
  `async_awaiter` or `offload()` awaiter in a local, went on after it and queued itself (`schedule_via_current()`) lost
  that wake when the awaiter was destroyed, and never ran again; in 3.3.0 too.

- **An awaited operation that throws as it starts unwinds its coroutine rightly under MSVC (Huly QB-1284).** An
  exception that leaves `await_suspend` ends the coroutine's objects and goes to its caller. MSVC 19.51, optimising,
  got it wrong for an `await_suspend` that returns `void`: it could destroy objects declared after the `co_await`,
  which nothing had constructed, an access violation for a `std::string` or a `std::shared_ptr`. Seen on a
  coroutine that awaited `async_awaiter` over an operation that throws, and on one that awaited a `shared_task` with no
  state; in 3.3.0 as well. Every awaiter of qb whose suspension can throw -- the channel's, the locks', the scopes', the
  requests' where an allocation is refused -- now returns `bool`, always `true`, which means the same and is unwound
  rightly. The virtual `awaiter_base::await_suspend` is unchanged: `timer_awaiter`, `socket_awaiter`, `async_awaiter`
  and `offload_awaiter` give `co_await` an overload beside it. An awaitable of your own has the same defect of the
  compiler to avoid: `readme/3_qb_io/coroutines.md` says how. Witnessed in `qb-io-test-unit-await-suspend-throws`, held
  by `scripts/check-awaiter-return.py`.
- **A timer started on a loop just made never fires before its delay (Huly QB-1284).** The loop's clock was read before
  its backend was made -- up to 42 ms before the loop was handed over, for a ring on a Linux 5.10 --, and a 20 ms
  `ev_timer` started there with `ev_timer_start()` could fire at once, in 3.3.0 too; it is read again as the loop is
  handed over. On the loop of a listener, `listener::current`'s among them, such a timer fired about 200 us early: the
  processor's counter was calibrated over that time once the loop was made. It is calibrated before now.

- **On Windows, a timed wait on a socket tells its timeout once its time has passed, never before (Huly QB-1284).**
  `socket::select()` -- and through it `handle_read_ready()`, `handle_write_ready()`, `connect_n`, `send_n`, `recv_n`
  and `udp::socket::read_timeout()` -- took the system's "nothing is ready" for the end of its wait. Windows counts a
  wait from its last timer tick, 1 ms apart in a process that uses qb-io: a `read_timeout()` of 2 ms came back after
  1.03 ms, and 295 calls in 1000 ended early; 3.3.0 has the same code. What is left is now waited for there, as after a
  signal: one system call more when the system came back early, and a timeout up to one tick later. A wait of nothing is
  still one question; a wait that finds its descriptor ready reads the clock once less. Linux, where no wait ended
  early, and macOS are unchanged. Witnessed in `qb-io-test-system-socket-options`.

- **libev's default loop made again after it was destroyed is a new loop (Huly QB-1284).** Its structure is static, and
  a program that calls `ev_loop_destroy()` on `ev_default_loop()` and makes it again found in the new loop what the old
  one had left: on io_uring and linux aio a count of active watchers one short, so that its run ended at once with the
  timers unfired, and everywhere a pending fork and the count of iterations. It starts from zeroes now, but for its user
  data and its release and acquire callbacks, which stay until they are set again. qb's own listeners make loops of
  their own (`ev_loop_new()`) and never had this. With it: a wall clock set less than half a second after the loop read
  it is the loop's at once where the realtime timerfd is built in (`QB_EV_USE_TIMERFD`, off by default), and a signal is
  told on a linux aio loop made with `EVFLAG_SIGNALFD`. See qev's CHANGELOG.

- **On io_uring, a refused entry for the kernel's backlog no longer loses watchers and burns a processor (Huly
  QB-1284).** With `QB_EV_BACKEND=iouring`, more than 128 descriptors ready at once and a filter that refuses the form
  of `io_uring_enter` that asks for the completions the kernel holds back: the answer was not read, the rest was never
  told, and the blocking pass spun until its deadline; 3.3.0 lost the same watchers. The refusal is noted and the loop
  goes on as an epoll loop, as for its other entries, also where it is met under a submission the kernel had refused
  (the entry on Linux 5.5 to 5.12 below). The same now holds for `poll(2)` on the ring. Three refusals still end the
  process, as in 3.3.0: `epoll_wait`; `epoll_create1` once the loop is up, in a forked child or as the loop leaves
  io_uring; `eventfd2` and `pipe2` both, where `eventfd2` alone leaves the loop a pipe. `epoll_create1` refused while
  the loop is made gives it the next backend. `epoll_ctl` refused with `EPERM` reads as the kernel's answer for a
  regular file: the descriptor is taken for always ready, and the loop goes round on it without a pause. The cases are
  in qev's suite.

- **With `QB_EV_USE_LINUXAIO=ON`, a descriptor closed between a pass that does not poll and one that does no longer
  ends the process or stays open (Huly QB-1284).** On a loop of the linux aio backend, a request queued by a pass under
  `EVRUN_NOPOLL` was submitted later even when its watcher had been stopped, changed or started again since: the process
  ended where assertions are compiled in, or the file stayed open behind `close()` and its peer never saw the end. In
  3.3.0 too. Not in a default build. The cases are in qev's suite.

- **With `QB_EV_USE_TIMERFD=ON`, a forked loop whose child cannot make its realtime timerfd again ends its run
  (Huly QB-1284).** The child's loop kept one active watcher too many for good when `timerfd_create` or its arming
  was refused there, or no descriptor was left: a run that should have ended never did, which 3.3.0's did. Not in a
  default build. The cases are in qev's suite.

- **On Windows a child process no longer inherits the pair a loop wakes itself through (Huly QB-1284).** The two
  connected sockets behind every loop's wake-up were inheritable handles: a child created with `bInheritHandles` got
  both ends and kept them open after its parent's loop had ended. They are made not inheritable. The case is in qev's
  suite (`test-win32-internals`).

- **A server that ends in its timer handler and then throws is no longer read after its end (Huly QB-1284).** The
  timer of an object that serves every peer -- an acceptor, a datagram object -- is armed again when its
  `on(event::timer&)` throws, which reads the object after its handler. 3.3.0 read nothing after that handler, so an
  object could end in it; one that ended there and then threw was read after its end (a use after free). The `catch`
  now asks the listener whether the object lives -- its timer's registration leaves the listener with it, whatever its
  type, derived from `destructible_in_handlers` or not --: ended, nothing of it is read; alive, it goes on and its
  timer is armed again, as before. A registration recycled at the same address for another object -- the handler ended
  its server, built another and threw -- is not taken for the ended one's, and one that `listener::clear()` detached
  in the handler is not armed again. Nothing runs for it on a fire that does not throw. Cases:
  `tests/io/system/async/timeout-handler.cpp`, under ASan.

- **On io_uring under Linux 5.5 to 5.12, a pass with many descriptors ready no longer ends the process (Huly
  QB-1284).** Those kernels refuse a submission (`EBUSY`) while completions that found the completion queue full wait
  for room in it, and the loop took the refusal for fatal: with `QB_EV_BACKEND=iouring`, about 190 descriptors ready
  when they are started or re-armed in one pass -- more than the loop's two queues hold -- ended the process, on
  Debian 11's 5.10 for one; in 3.3.0 too. The loop now reads its completion queue and submits again; a refusal with
  nothing to read stays the error it was. A submission that passes costs no instruction more, a blocking pass 3
  (g++ 14) or 4 (clang 19), and Linux 5.13 and later never refuse so. The loop's cases are in qev's suite, which makes
  the refusal itself at the system call; on Debian 11's 5.10.46 the kernel's own refusal was met a hundred times in a
  run, and recovered from each time.

- **A seccomp filter put on a process once its loops are up no longer ends it (Huly QB-1284).** A process that
  restricts itself after it has started -- its listeners built, the loop's calls asked and working -- met the refusal
  at a later pass: an errno the call does not have, which the loop took for fatal (`(libev) epoll_wait: Operation not
  permitted`, or `(libev) io_uring_enter (submit)`, then `abort()`); in 3.3.0 too. A call the loop chose as it came up
  and that a filter refuses later now leaves the loop serving its watchers through the oldest path's calls, where the
  filter lets those through: `epoll_wait` for `epoll_pwait2`, and an epoll loop for an io_uring one
  (`QB_EV_BACKEND=iouring`) whose `io_uring_enter` or `timerfd_settime` is refused -- every descriptor armed again,
  `ev_backend()` answering `EVBACKEND_EPOLL` from there on. Where the filter refuses those calls too, the loop ends
  as it did in 3.3.0. After the fall-back from `epoll_pwait2` a blocking wait is asked for in whole milliseconds
  rounded up, as on a kernel without the call: a timer under a millisecond away fires up to a millisecond late, never
  early. An errno the call does have is still the error it was. A non-blocking pass that is not refused costs no
  instruction more; a blocking pass costs 5 more on epoll with g++ 14 (4 with clang 19). With `QB_EV_USE_LINUXAIO=ON` or `QB_EV_USE_TIMERFD=ON` the linux aio backend and the realtime timerfd follow
  the same rule. Cases: `tests/io/system/async/refused-syscall.cpp` puts a real filter on a process of its own once
  its listener has served, for `epoll_pwait2` and for `io_uring_enter`; the loop's cases are in qev's suite.

- **On io_uring, a forked child's loop keeps its count of active watchers (Huly QB-1284).** After `ev_loop_fork()` (`ev::loop_ref::post_fork()`) the
  backend is made again, and the reference the loop gives up for its own timerfd watcher was given up once more
  without being taken back: one active watcher short per fork, so a child's run over a single timer ended at once, the
  timer unfired. In 3.3.0 too, under `QB_EV_BACKEND=iouring` alone. The loop's case is in qev's suite.

- **Under a seccomp filter that refuses `epoll_pwait2`, a program no longer ends at its first wait (Huly QB-1284).**
  The event loop asks the kernel for `epoll_pwait2` once, as it comes up, and took every answer but `ENOSYS` for "the
  call is there". A seccomp filter written before the call existed (Linux 5.11) -- a container runtime's default
  profile, a service's `SystemCallFilter=` -- answers it with the errno the filter was written with, `EPERM` in most:
  the loop believed it had the call, its first blocking wait failed, and a wait that fails ends the process
  (`(libev) epoll_wait: Operation not permitted`, then `abort()`). Any program that waits was concerned -- a parked
  core, `qb::io::async::run()` -- since 3.2.0, on Linux with glibc 2.35 or later. The call now serves only if it WORKED
  when the loop asked (asked again when a pending signal interrupts it); refused, whatever the errno, the loop waits
  through `epoll_wait`, in whole milliseconds, as on a kernel without the call. A filter put on a process after its
  loops came up has an entry of its own in this section.
  The same rule now holds wherever the loop counted on a call it had not seen work: io_uring's `io_uring_enter` and
  the `timerfd_settime` of its timerfd are asked once as the backend comes up, so `QB_EV_BACKEND=iouring` under a
  filter that lets `io_uring_setup` through and refuses those gives the listener its default backend, with the line it
  prints for an unavailable backend, where the first pass ended the process; and with `QB_EV_USE_TIMERFD=ON` or
  `QB_EV_USE_LINUXAIO=ON`, the realtime timerfd's arming and linux aio's `io_submit` and `io_getevents` likewise.
  Cases: `qb-io-test-system-refused-syscall` (new, Linux only: a seccomp filter on a process of its own per case,
  `EPERM`, `ENOSYS` and `EACCES`); the loop's own cases are in qev's suite.

- **A QUIC client's timeouts are counted from its start, not from the making of its backend (Huly QB-1284).** ngtcp2 was
  given the time the backend was made as the connection's first. A client started more than its `handshake_timeout`
  after that, 10 s by default, was told closed at its first timer, before a packet came back. Two roads led there in
  3.3.0: a `connect()` after one that had returned false, the endpoint keeping the backend the first had made, and a
  backend made early and given by `set_backend()`. Run on both, 11 s apart: closed at once in 3.3.0, connected now.
  `backend::on_timeout(now)` takes a `now` sampled before the client's start: it is held at the last time the library was
  given. In 3.3.0 one before the start aborted in a libngtcp2 built with its assertions, and one before the making of the
  backend told an idle timeout.
  Witnessed in `qb-io-test-system-quic-handshake` (`QuicHandshakeNativeBackend.AClientsHandshakeTimeoutIsCountedFromItsStart`,
  `.AClientsTimerServedWithATimeBeforeItsStartClosesNothing`).

- **A QUIC client whose first datagram is lost or late connects without waiting for its probe, and a server tells nothing of a
  connection ngtcp2 asks it to drop (Huly QB-1284).** A client that offers a post-quantum key share, as OpenSSL does by
  default, sends its first flight in two datagrams. When the second came first, or alone, from an address nothing proved,
  ngtcp2 asked the server for a Retry and for that connection to be dropped (`NGTCP2_ERR_RETRY`). The server did neither:
  it told the program `connection_closed` for an id it had never told connected, sent nothing, and the client waited for
  its probe, a second away -- 1 005 ms to connect over an in-process link in 3.3.0. The server sends that Retry now, 101
  bytes for 1 200, even with `enable_stateless_retry` off, and keeps nothing of the datagram: connected after 6 ms.
  It checks the token the client comes back with, which proves its address; a connection that the late first datagram made
  meanwhile is let go, untold. With Retry on, the token's flight met the same in 3.3.0, 1 008 ms; the token given to
  ngtcp2 (above) has the server keep the part that came first.
  A first datagram that no key reads -- altered on the way -- told such a close too: it is dropped (`NGTCP2_ERR_DROP_CONN`),
  nothing told. A handshake that fails later, or that shares no protocol with the server, tells its close as before.
  Witnessed in `qb-io-test-system-quic-handshake` (`QuicFirstExchange`, `QuicFirstAnswer`) and
  `qb-io-test-system-quic-native-alloc-failure`.

- **A QUIC server reads a connection's first datagram once, and gives ngtcp2 the token it checked (Huly QB-1291).** The
  accept is the only read, and `packets_received` and `bytes_received` count the datagram once. With Retry on, the default,
  ngtcp2 takes the address the token proves, and no other, as validated (RFC 9000, section 8.1.2): a chain of 8 or 12
  certificates asks for one round trip less from a client whose first flight is one datagram. With `enable_stateless_retry`
  off, an answer longer than three times what the client sent waits for its next datagram, one round trip more (section
  8.1): a certificate chain above about 2 800 bytes, or 5 200 beside a post-quantum key share. A shorter chain, or Retry,
  avoids it.

- **Replacing a TLS `Context` callback that was the last owner of the object the Context lives in no longer reads the
  Context after it (Huly QB-1284).** `Context::on_keylog()`, `on_verify()`, `on_sni()`, `on_ocsp_staple()` and
  `on_ocsp_response()` assign the callback into the state their `SSL_CTX` carries, then read the Context again to
  install or remove OpenSSL's hook. The assignment ends the callback it replaces -- and, with Microsoft's standard
  library, the small closure it moves from. A callback that held the last owner of the object a program keeps the
  Context in ended that object inside the setter, the Context and its `SSL_CTX` with it: the assignment wrote into a
  state already freed, and the setter read a Context already gone (AddressSanitizer: heap-use-after-free at each of
  the five, with clang and libstdc++ for a callback replaced, with MSVC for a callback given too). In 3.3.0 as well.
  Each setter now holds a reference of its own to the `SSL_CTX` for the whole call, and reads nothing of the Context
  once it has assigned. Witnessed in `qb-io-test-unit-ssl-context-value`.

- **What an insertion is given may be in its flat table (Huly QB-1284).** An insertion that made a
  `qb::unordered_flat_map` or a `qb::unordered_flat_set` grow moved the values to their new slots, then read the key
  and the value it was given: when these were references into the table -- `map.emplace(key, map.at(other))`,
  `map[map.begin()->second]`, `insert()`, `try_emplace()`, a set's `emplace()` --, it read a value moved from, in
  slots already freed. They are read first, once the larger slots are there. And an allocation refused leaves the
  table whole, every entry found, once: a refused growth could leave an entry counted and out of reach, and a growth
  refused while another moved the values lost those not moved yet. The same goes for a hash or a value's destructor
  that throws as the values move; an entry whose hash throws again as it goes back is destroyed, once, and counted
  out. 3.3.0 has all of these defects. What was given stays the caller's when nothing is inserted, but a key or a
  value given up (`std::move`) may be lost, as in 3.3.0, in three places: where an entry pushed on by the new one
  finds no slot, in a second growth in a row, and in `try_emplace()`.

- **A `qb::unordered_map` is whole after a hash, a comparison, an allocation or a value's destructor that throws, and
  loses no entry to its maximum load factor (Huly QB-1284).** In 3.3.0, and for `qb::unordered_set` too:
  - A hash that threw while the table took another array -- an insertion that grew it, `rehash()`, `reserve()` -- left
    the entries not yet moved in an array nobody held, never destroyed nor freed, and `size()` counting them. The table
    now holds the entries it held, in the array it had. Under `ska::prime_number_hash_policy`, or a policy of the
    program's own, the entries that go back are hashed again, and one whose hash throws again is destroyed, once, and
    counted out.
  - A value's destructor that threw out of `erase()` left its entry in the table, no longer counted, to be destroyed
    again with the table; out of `clear()`, a slot kept entries already freed. With MSVC's library, whose
    `std::destroy_at()` is `noexcept`, it ended the program. The entry is freed, and those `clear()` had not reached
    stay in the table, found and counted.
  - `max_load_factor(f)` with an infinite `f`, then `rehash(0)`: the table dropped its array with every entry in it. A
    table that holds entries keeps one slot at least. The magnitude of `f` is what the table keeps, and a NaN as
    infinity; `max_load_factor()` answers the factor the table uses. A negative factor made an insertion double the array
    until an allocation was refused, or never return.
  - A number of slots that no `size_t` holds -- under a factor of 0, or for `reserve(SIZE_MAX)` -- was converted all the
    same, and read 0 on one compiler and 2^63 on another. `rehash()` and `reserve()` go on without it on every
    compiler; an insertion that must grow the table is refused at once, where it could double the array until an
    allocation was refused.
  - `ska::power_of_two_hash_policy` made an array of no slot for more than 2^63 of them, which the next search read past
    its end, in `qb::unordered_flat_map` too: the allocation now refuses it. The default policy makes two slots of such
    a count, as before.

  Witnessed in `qb-core-test-unit-unordered-map-contract` (`AHashThatThrowsWhileTheTableTakesAnotherArrayLeavesItAsItWas`,
  `WhicheverStepThrowsTheTableIsWholeAndNothingIsLeaked`, `WhateverTheMaximumLoadFactorATableKeepsItsEntries`,
  `ADestructorThatThrowsOutOfTheTableLeavesItWhole` and seven more).

- **A flat table keeps its values under every maximum load factor, and refuses an insertion for which no table is large
  enough (Huly QB-1284).** In 3.3.0, `qb::unordered_flat_map` and `qb::unordered_flat_set` had what is said of
  `qb::unordered_map` above, and now have the same answers. Under a factor of 0 or near it an insertion never returned,
  or doubled the table until an allocation was refused; it is refused at once, the table as it was. Under an infinite one
  `rehash(0)` dropped the slots with the values in them. The table keeps the magnitude of the factor it is given, and a
  NaN as infinity. And with `ska::prime_number_hash_policy`, a number of slots close to the greatest a `size_t` holds
  made an array of a few dozen, written past its end: the allocation refuses it. In both tables an insertion under a
  small factor takes one array, of the size the table came to by one array after another.

- **A `qb::unordered_map` of one slot keeps its entry when it grows (Huly QB-1284).** With the power-of-two policy
  (`ska::power_of_two_std_hash`), `rehash(1)` of a map or a set that holds one entry makes an array of one slot; the
  next insertion that grew the table left that entry behind -- `size()` said two, the key was not found, a walk
  visited one entry, and the entry and its array were never freed. `rehash()` took a table with no slot above the
  first for a table with no array of its own. 3.3.0 has it, and never destroyed such an entry at the table's end
  either.

- **On Windows, a TLS client trusts the authorities Windows trusts, and connects to a public server (Huly QB-1284).**
  `Context::client()`, `Context::trust_system()`, a client socket given no context and a QUIC client load OpenSSL's
  default locations. On Windows those hold nothing, and OpenSSL calls that a success: every public server was refused
  with code 20, `unable to get local issuer certificate`, until the program named a CA file. These four now also ask
  Windows. qb trusts no authority that Windows would refuse for that role at that date: Windows judges the peer's
  chain, and OpenSSL is given the root it ends at, out of the store `ROOT`, and verifies as before.
  What a program sees change, on Windows alone:
  - a client accepts the servers Windows trusts;
  - **so does a client that names its own authority.** With 3.3.0, `Context::client().trust("ca.pem")` trusted that
    file alone on Windows, OpenSSL's default locations being empty there. It now trusts the file and what Windows
    trusts, as it always has on Linux and macOS, where the file is added to the system's authorities. The same goes
    for an authority given to a `client()` through `native()`. A program that wants its file alone, on every system,
    writes
    `Context::adopt(SSL_CTX_new(TLS_client_method())).min_version(TlsVersion::v1_2).trust("ca.pem").verify(VerifyMode::peer)`.
    A raw `SSL_CTX` that the program loads itself trusts what it did, and so does a QUIC client that `SSL_CERT_FILE`
    gives its authority;
  - a server that called `trust_system()` and asks its clients for a certificate accepts the clients Windows trusts
    for client authentication, where it accepted those of its own files alone. A server that means its own clients
    names its own authority with `trust(file)`, and does not call `trust_system()`.

  What does not change: a chain that leads to an authority of the program's own is verified with the searches of
  3.3.0, and Windows is not asked; `SSL_CERT_FILE` and `SSL_CERT_DIR`, where one is set, are trusted alone; the codes
  are OpenSSL's -- 62 for a wrong name, 10 when the peer's own certificate has expired, 20 for an authority nobody
  trusts, and for a chain that Windows refuses because an issuer or its root is out of date, at the date the program
  verifies at (a server that sends an expired issuer while Windows holds a current one gives 10); a call to Windows
  that fails adds nothing, and the next connection asks again. Nothing is downloaded and no revocation is checked: a
  server whose authority Windows has not fetched yet is refused with 20. An authority removed from `ROOT` while the
  program runs is refused a moment later, once Windows has told the process. A peer can make a connection that asks
  Windows cost more than an ordinary one, up to the certificates the connection takes (`SSL_get_max_cert_list()`, 100
  kB by default): the TLS page gives the figures and how to lower it. qb-io links `crypt32` on Windows, and the
  installed package asks for it.
- **`send_n()` and `recv_n()` take what came while their thread was held past their bound (Huly QB-1284).** The bound was
  read after the wait, before the transfer it had waited for: a thread not scheduled in time, a process stopped, or a
  signal handler that outlasted the bound, made `recv_n()` answer 0 with the octets there to read, and `send_n()` a short
  count with room to write. The bound now limits the waits alone: once it has passed, what can be transferred at once is,
  and the short count that remains is told `ETIMEDOUT`. On Windows the last error now says why any short count is one:
  it was read as 0, cleared by the call that makes the socket blocking again.
- **The end of a connection asks for one `shutdown()` (Huly QB-1270, QB-1284).** `stream::close()`, and an io object whose
  peer ended the connection, disconnect the socket, then close it, and each of the two made the same shutdown of both
  directions: two system calls in 3.3.0, and three on macOS since a shutdown there sends the FIN after the peer's own.
  One is made, two on macOS once the peer has ended. What the peer reads is the same, the TLS alert first and a duplicate
  of the descriptor held elsewhere included. A transport of the application's that replaces `disconnect()` or `close()`
  is asked both, as before.
- **`sys::file_to_pipe` opens a file of 2 GiB or more on Windows (Huly QB-1284).** `open()` asked the file's size in 32
  bits there, which the C runtime refuses for such a file, and answered `false`. The size is asked in 64 bits.
- **No path ends the process on Windows, and a Unix socket is found under its own name (Huly QB-1284).** In 3.3.0
  `connect_un()`, `n_connect_un()`, `listen_un()`, `bind_un()` and the `start()` of `file_watcher` and
  `directory_watcher`, all `noexcept`, converted a path to the process's ANSI code page, and a name that page lacks
  ended the process. A Unix path is now given in UTF-8, as Windows reads it, in any alphabet. A watched name is still
  read in the code page, and one that is not in it is not watched: the watcher's `_async_event.is_active()` is then false,
  and `errno` is `EILSEQ`. A name that has no UTF-8 is an error too. On POSIX nothing changes.
- **A TCP connect that reaches the socket itself is refused (Huly QB-1284).** TCP lets a socket connect to the address
  it is bound to. A client that keeps trying a server of its own machine that is down, at a port the system also gives
  out as a local one, is one day given that port: in 3.3.0 the connect answered 0, the client read what it had written,
  and the server could not bind its port again. Every connect of the TCP and TLS sockets, timed or not, now compares its
  two ends and answers -1 with `ECONNREFUSED` when they are one. On Linux the socket is then unconnected, and a port the
  system chose for it is given back; elsewhere it is closed by a reset, and its port is free at once, unless a duplicate
  of the descriptor holds it. macOS refuses such a connect itself over IPv4, `EINVAL`, as in 3.3.0: that error is told
  as it came and the socket stays open. The loop's connects -- `qb::io::async::tcp::connect()`, its coroutine form,
  `starttls_connect()` --, which handed over an open socket and no error, now try the next address, or complete with
  that failure. A program that completes a non-blocking connect itself asks
  `qb::io::socket::refuse_self_connection(handle, port)`, new; answered no, it leaves the last error alone. A socket the
  program bound to the port it then connects to is refused too. What it costs: one `getsockname()` a connection. With
  clang 19 a TCP connect, its accept and the two closes execute 555 instructions where 3.3.0 took 532; with g++ 14, 683
  where it took 705. A datagram socket's `connect()` makes it too, once a connect and never a datagram -- 130
  instructions where 3.3.0 spent 84, g++ 14 --: a socket does not know the type it was opened with, and asking the
  system would be that call again. The static `socket::connect(handle, endpoint)` asks nothing.
- **On Windows a refused timed connect is told refused, when Winsock knows it (Huly QB-1284).** Winsock reports a failed
  non-blocking connect in the except set of `select()` alone, which `connect(..., timeout)` did not ask: the wait lasted
  its whole timeout and told 0 in 3.3.0, as a deadline that elapsed. It now answers `WSAECONNREFUSED` after about two
  seconds, the time Windows takes to send its SYN again -- 2 047 ms where a 15 s timeout took 15 000 --, and over a list
  of endpoints the next one is tried then. POSIX told it at once already.
- **The timed socket calls take a descriptor past `FD_SETSIZE` (Huly QB-1284).** `connect(..., timeout)`, plain and TLS,
  `connect_n()`, `send_n()`, `recv_n()`, `handle_read_ready()`, `handle_write_ready()` and `udp::socket::read_timeout()`
  waited with `select()`, whose sets hold the descriptors under 1024 on Linux and macOS: in 3.3.0 a process that held a
  thousand of them had every timed connect fail with `EINVAL`. Past that bound they now wait with `poll()`, in whole
  milliseconds rounded up; under it they wait with `select()` as before. macOS' `select()` takes no more than a hundred
  million seconds, three years: there a longer wait, one of `qb::duration::max()`, answered `EINVAL` with data waiting.
  It is now made of several, and goes on. `qb::io::socket::select()`, which hands its caller the sets, still refuses
  such a descriptor. Windows' sets hold any socket.
- **A Unix path that does not fit is refused, never cut to the path of another socket (Huly QB-1284).** An address holds
  107 octets of path and its NUL on Linux and Windows, 103 on macOS and the BSDs. In 3.3.0 `endpoint::as_un()` cut a
  longer path to that and the call went on: `listen_un()` bound another file than the one asked and answered 0,
  `connect_un()` reached whatever server listens at the cut path, and a datagram went to the socket bound there -- two
  paths that share their first 107 octets were one socket. Such a path now names no address: the endpoint is false,
  `endpoint::path_too_long()` says why, and listen, bind, connect and send answer -1 with one error on every system,
  `ENAMETOOLONG` (`WSAENAMETOOLONG` on Windows: `qb::io::socket_error_name_too_long`), before the system is asked. A
  send refuses it on a connected socket too, whose peer an EMPTY endpoint names, and a datagram object drops and counts
  that datagram as any its destination refuses. A program whose server and clients all gave the same long path, and met
  at the cut one, now has both refused: shorten the path. A path of 107 octets is served as before. An endpoint made of
  a `sockaddr_un` whose path fills `sun_path`, with no NUL, holds it whole: it was read past the structure, then cut. On
  macOS and the BSDs, where an address says its own length, one is read no further than that. `udp::socket::bind()` on a
  socket of another family now tells `EAFNOSUPPORT`, as `tcp::socket`'s calls do. What it costs a datagram: its send
  asks whether the address given is one, and whether the socket was adopted with a Unix peer (under the datagram
  objects' errors), 4 instructions more than in 3.3.0 with g++ 14 and 8 with clang 19; its receive asks whether an
  endpoint can hold the sender's address, 6 and 3.
- **`listen_un()` and `listen("unix://...")` work on Windows (Huly QB-1284).** In 3.3.0 every one failed there: the
  listener set `SO_EXCLUSIVEADDRUSE`, an option about a port, on a socket that has none; Winsock takes it, then
  answers that socket's `bind()` `WSAEOPNOTSUPP`. The options of a port are now asked of IPv4 and IPv6 sockets alone,
  as is `TCP_NODELAY` by `tcp::socket::init()` and `tcp::listener::accept(socket &)` -- which left its refusal in the
  thread's error behind a call that succeeded -- and `SO_BROADCAST` by `udp::socket::init()`. The Unix sessions, plain
  and TLS, the timed and the non-blocking connects and the close after the peer are tested on Windows as on POSIX. A
  server's file behaves the same on both: it outlives the server, a bind over it answers `EADDRINUSE`, a connect to it
  is refused, and removing it is the program's. `udp::socket::init()` and `bind()` that fail to open their socket now
  tell why -- the options asked of the socket that was not there replaced the reason with `EBADF`, and `bind()` went
  on --: on Windows `bind_un()` answers `EAFNOSUPPORT`, for it has no Unix datagram socket.
- **A timed connect to a Unix socket whose server's backlog is full is told refused, not connected (Huly QB-1284).**
  Linux answers a non-blocking `connect()` to such a socket `EAGAIN`, with nothing under way: the socket stays
  unconnected, polls writable, and its `SO_ERROR` reads 0. In 3.3.0 `connect(uri, timeout)`, `connect(endpoint,
  timeout)` and `connect_n(endpoint, timeout)` took that answer for a connect under way and returned 0 at once -- the
  first write failed with `ENOTCONN`, and a retry policy had counted a success. They now return -1 with `EAGAIN`, as the
  system told it; over a list of endpoints the next one is tried. The TLS socket's connects tell the same, and make no
  TLS session on a socket that is not connected. The loop's connects -- `qb::io::async::tcp::connect()`, its coroutine
  form, `starttls_connect()` -- completed with an open socket and no error there; they now try the next address, or
  complete with the failure, `EAGAIN`, and a retry policy counts it. A program that asks a non-blocking connect's error
  itself asks `qb::io::socket::connect_in_progress(error)`, new: true for `EINPROGRESS` and `EINTR` on POSIX -- a timed
  connect that a signal interrupts now waits for its end instead of failing --, for `WSAEWOULDBLOCK` on Windows, which
  is unchanged. `qb::io::socket_no_error()` stays what it is for reads and writes.
- **The configure says what the compiler answers to a `QB_SANITIZE` it refuses (Huly QB-1284).** A name that is no
  sanitizer's, one the compiler has not for its target (`leak` and `memory` with Apple's clang, `memory` with g++), two
  that exclude each other, a list with a space in it: the configure said "Sanitizers enabled" and every unit of the build
  then failed. The configure now compiles one empty program as a unit of qb is compiled -- the toolchain file, the
  target, `CMAKE_CXX_FLAGS` and the configuration's, the options a project gave the directory by `add_compile_options()`
  before it added qb, qb's own -- and warns when that fails, with the value and the compiler's own words. It stops
  nothing and takes nothing back: every unit of qb is given the value as it is written, as in 3.3.0, and the build
  judges. A value may want an option the configure does not see -- clang's `cfi` wants `-flto`, and a project may give it
  to qb's targets once qb is added: such a build warns, and succeeds. What was not asked is said in one line: a generator
  expression, in the value or among the directory's options, and what the libraries of `link_libraries()` give. An option
  of `add_definitions()` is not seen. No program is linked, so a tree that links none is asked the same. It costs one
  compile at each configure, and one a configuration where a multi-configuration tree refuses the value. With cl and
  clang-cl nothing changes. `readme/7_reference/cmake_options.md` says how the list is written, where `leak` and `memory`
  are found, and that a program linking an instrumented qb needs the same `-fsanitize=`. Held by
  `qb-core-test-unit-sanitize-refused`.

- **A date the wall clock does not hold is its nearer end or "no", never another date (Huly QB-1284).** With libstdc++
  the clock counts nanoseconds and ends in 2262: `parse_utc("9999-12-31T00:00:00Z", ...)`, `wall_from_unix_seconds()`,
  `wall_from_unix_millis()` and `date::to_wall_time()` overflowed and gave the year 1816. `parse_utc()` and
  `from_iso8601()` now answer `std::nullopt`; the others, which have no "no", give `wall_time::min()` or
  `wall_time::max()`. `qb::date` holds the days an int32 counts, on every platform, and stops at its ends;
  `date::parse()` says no past them; `year_month_day()` answers a value that is not `ok()` past the year 32767, not
  another year. `unix_nanos()`, `calendar_interval::to_micros()` and `from_ev_seconds()` stop at their limits, and no
  text of a time of day or of an interval is cut at an `int` of hours. `tests/core/unit/system/time-edge.cpp` sweeps
  each limit.
- **`format_utc()` and `to_iso8601()` never end the process, and write the same text on every platform (Huly QB-1284).**
  Microsoft's `strftime` calls the invalid parameter handler, whose default ends the process, for a year past 9999, which
  its clock holds, and for `%s` or `%k`. The conversions that are numbers are now written by qb; the names of days and
  months, and the numbers of weeks, stay `strftime`'s, and where Microsoft's would not return the answer is the empty
  string the text always promised. `%z`, `%Z` and `%s` are UTC's: they were the machine's time zone's. So are they under a
  flag, a width or a modifier that Microsoft's, glibc's or Apple's `strftime` reads before them (`%-z`, `%EZ`, `%15s`):
  the text is the one that library writes on a machine set to UTC, so a program that ran there reads what it read. With
  another C library such a conversion stays its own.
- **`parse_time_of_day()` reads a decimal fraction (Huly QB-1284).** `"14:30:45.5"` is half a second past; it was five
  microseconds. A fraction of six digits, what `format_time_of_day()` writes, reads as before.

- **A `qb::io::uri` may have static storage: it is built, copied, moved, read and destroyed at any moment of a
  program, before `main` and after it (Huly QB-1284).** A uri with a scheme and no port reads its default port in a
  table. In 3.3.0 that table has a constructor, which runs before `main` with the initialisers of qb's own files, and
  the order of the initialisers of two files is the linker's: a program with such a uri at namespace scope -- `const
  qb::io::uri api{"https://api.example/"};`, or a client made from one -- whose files come before the static library
  in the link ends with a segmentation fault before `main`; and a uri that the destructor of a static object makes
  reads the table after its destruction. The table, its 658 schemes and its index are now constants the compiler
  builds: `uri` depends on no initialiser and no destructor. A scheme is looked up once, whatever its case and without
  allocation, and has the port it had. These constants hold no pointer: the loader of a shared library or of a
  position-independent program has nothing to write in them (`qb-io-test-unit-uri-tables`, which reads the object with
  readelf or dumpbin). Witnessed in `qb-io-test-unit-uri-static-storage`, linked before the library:
  its uris are parsed before `main`, and one of its static objects makes others after it.
- **A trait that redefines `convert()` under the `fold()` of its base is served by that `convert()` on every path of a
  case-insensitive map (Huly QB-1284).** `qb::icase_basic_map` -- `icase_map`, `icase_unordered_map` -- stores the key
  its trait's `convert()` builds and looks a key of up to 128 bytes up through the trait's `fold()`, which 3.3.0 found
  by name: a trait that derives from `qb::string_to_lower` and redefines `convert()` alone inherits that name. In 3.3.0
  such a trait had its keys stored by its own `convert()` and its lookups of up to 128 bytes -- `find()`, `at()`,
  `has()`, `erase(key)` -- folded by the inherited ASCII `fold()`: where the two differ, a short key was never found nor
  erased, while a longer one, and every insert, went through `convert()` and met its entry.
  A `fold()` agrees with the `convert()` it was written beside, and the map now asks which of the two a trait declares
  anew:
  - a trait that keeps the `fold()` of its base -- `qb::string_to_lower`, or the one its `folds_as` names -- under a
    `convert()` of its own is served by that `convert()`, insert and lookup alike: a key put in by any form is found,
    erased and replaced by every other. Its `lookup_fold_capacity` is 0, and a lookup of a key of up to 128 bytes builds
    a `std::string` where 3.3.0 folded the key on the stack: one allocation for a key past the standard library's
    small-string capacity (measured on one `find()`: from 16 bytes with libstdc++, from 23 with libc++);
  - every other trait has its lookups of up to 128 bytes folded by its `fold()`, as in 3.3.0: one that declares neither
    anew, one that declares both, one with a `fold()` of its own, one that imports the converters with `using` and adds
    one for keys of its own, one that derives from no `qb::string_to_lower`. A build with assertions compares the two
    functions on each key such a lookup folds, unless they are known to agree, and stops where they do not: 3.3.0 missed
    the key and said nothing;
  - a trait whose `convert()` agrees with the `fold()` it keeps says so by naming itself, with the member `using folds_as
    = <the trait>;`: `fold()` then serves its lookups. The map also takes its `static void fold_in_place(char *,
    std::size_t)`, if it offers one, for a `std::string` given up to an insert (under Changed), and takes it from no trait
    that has no such name. A trait derived from it inherits the name, which says whose folds it has and never that they
    are its own.

  `find()`, `at()` and `has()` take a `const char *` on every icase map: a map that converts its lookups -- a base map
  without view lookup, or a trait served by `convert()` -- goes through a view of it, where two `convert()` overloads
  tie on the pointer. `emplace()`, `try_emplace()`, `operator[]` and `erase(key)` take none, as in 3.3.0, and the
  reference no longer lists that form for them. Witnessed in `qb-core-test-unit-icase-map-trait`, which crosses 19
  ways to put a key in with 64 ways to reach it, at 12 and at 200 bytes, in both map kinds, and in
  `qb-core-test-unit-icase-map-compat`.

- **At the sites listed here, a name one of qb's bases declares is asked of that base: a member of the program's
  class under the same name answers nothing there (Huly QB-1284).** A base of qb's reaches the class built on it to
  ask what another of qb's bases declares there, and that class is the program's. Asked by name of the class, the
  answer was the program's as soon as its class had a member of that name, declared for something of its own -- or
  the class stopped compiling.
  The question now has its receiver: the base, found among the bases of the class (`qb/utility/part.h`). The selectors
  live in the `detail` namespaces. The callable selectors are objects. No name is added to `qb` or to
  `qb::io::async`, so a `part` or an `io_base` of the program's own -- a function, a variable, a type -- stays the one
  named under `using namespace qb;` and `using namespace qb::io::async;`, and the one called on its actor or on its
  session. A class built on none of the bases asked for is asked itself: the names are its own contract then, as they
  were. So is a class on two io bases, such as a `use<T>::file` it tails beside an `output<T>` it writes through: only
  the class knows which of its transports serves which base, and it says so by the names it brings into its scope.
  A timer uses the io base of the complete class; on a class with two, what its `on(event::timer&)` throws ends each
  of them that had not ended, with `handler_error`, as it ends a class with one.
  `AProtocol<_IO_>` befriends the class its component names `base_io_t`, as in 3.3.0: a class of the program's named
  so reads what the protocol protects. Dispatch goes through `IProtocol` and asks for no friendship, so a component
  whose `base_io_t` is no type, or a private one it does not let its protocol name, and one still incomplete where its
  protocol is instantiated, has a protocol without a friend: 3.3.0 refused the three.
  One program of 3.3.0 is refused, on every compiler, once an object of its class is made: a class template given a type
  that is an error to instantiate, on a private or protected `tcp::client` that is a server's session or stands on a
  transport of the program's own, or on a `quic::client` of a server, where the class is final or its destructor
  virtual. Nothing can be built on such a class, or may not, and its own name is not enough to name that base: it is
  looked for in the class itself, which instantiates what its template was given. Make that base public, or give a type
  that can be instantiated.
  The trivial `part` selector is always inline on GNU/Clang, including `-O0`.
  Asked of the base:
  - **TCP and UDP clients, acceptors and file watchers.** The async loop reads `transport()` through the component
    that supplies it, as it does the operations listed under Changed where the class names none of its own, and
    `held_input()` and `last_read_filled()` through qb's TLS transport, or a transport that says that it
    `holds_input`. `file<>::ident()` uses the file's transport. UDP record boundaries, the write request, its retry
    counter and `head_writes_on()` belong to the transport. A name in the application could hide buffered input on
    resume, leave part of a TLS record unread or direct a write to the application's own queue. The component's
    `accepts_connections` determines whether a handler exception ends a connection. A timer uses the io base for
    `disconnection_reason()`, `disconnect(int)` and `is_connected()` even when the class declares its own `base_io_t`.
    A server session cannot opt into `destructible_in_handlers` by declaring `has_server` false. The component's
    `has_server` and `server()` determine which server receives notice when a TCP session ends.
  - **`has_server`, `server()`, `connection_id()` and `id()` of a QUIC session**, of its `quic::client`, when the
    session ends (`buffered_io::dispose()`). In 3.3.0, a session class that declared a `has_server` of its own, false,
    was never told to its server, which kept the session for good; with a `connection_id()` or an `id()` of its own,
    a server told by ids was told of another stream and kept this one; with a `server()` of its own, the object it
    returned was told in place of qb's server, and the class did not compile when that object took no such call. The
    session's `on(event::disconnected)` runs under a frame of the endpoint of the server its base has, whatever
    `server()` its class declares.
  - **`base_io_t`, the member type a session's io base was reached by.** `io_handler` befriends the io base found
    among the bases of the session's class, and reaches a session it stops or ends through it. In 3.3.0 the friend
    is the type the session names as `base_io_t`. Naming the same base works. Naming another type can leave the
    base without access to the registry's protected `disconnected()` when disposal calls it. A session class
    a program builds on none of qb's bases names its io base by that member type, as it did -- it is the contract of
    such a class --, and is its own io base when it names none. `pipe.h`'s `operator<<(stream &, const pipe<char> &)`
    tells an async io object from a stream by its bases too: a stream of the program's whose class has a member type
    named `base_io_t` is a stream, an io object whose class hides the name is an io object.
  - **`max_message_size()` of an io class**, of its io base, where the varint and netstring framers read the cap a
    frame is refused against: the cap the component runs with, `set_max_message_size()` included, whatever
    `max_message_size()` its class declares.
  - **`out()` of a TCP session**, of its `tcp::client`, where `io_handler::extractSession()` reads whether output is
    still queued: the transport's queue, whatever `out()` the session's class declares.
    The registry uses the TCP client's `transport()` to install and extract the socket.
  - **`connection_id()`, `id()`, `pendingRead()`, `pendingWrite()`, `out()`, `append()`, `process()`, `is_connected()`,
    `is_disposed()` and `dispose()` of a QUIC session**, of its `quic::client` or, for a session written directly
    on `detail::session_base`, of that base, where the QUIC registry
    (`quic::io_handler`) keys the session, feeds it, hands its output over, gives back what its input holds and ends it;
    **its io base**, whose `disconnect(int)`, `disconnection_reason()` and `protocol()` the registry reads, the one its
    stream base names. The server's `quic::endpoint` supplies both `transport_epoch()` and `extend_stream_credit()`
    when registration returns the replaced session's unread bytes on the same connection. In 3.3.0 the feed and
    hand-over ask the class for `append()`, `process()`, `pendingRead()`, `pendingWrite()`, `out()`, `connection_id()`
    and `id()`. An `id()` or `connection_id()` that answers differently sends output to another stream or connection.
    A `pendingWrite()` that says none, an `out()` with different parameters or a data member named `id` skips the
    hand-over. The explicit FIN path still calls `id()`. A data member named `connection_id` breaks compilation of
    the send. Hiding `append()` or `process()` skips the feed. A failed process with no output already calls
    `dispose()` in 3.3.0. The state and reason checks, explicit disconnects, protocol end, epoch check and further
    paths to disposal are new. Reading the class there can leave an ended stream without a reset, end a disposed
    session again, skip disposal or credit, or return no session after registration. A session built on none of qb's QUIC session
    bases supplies those operations itself, as in 3.3.0. In 3.3.0 the registry asks the class for
    `account_written()` after a send and for the admission setters. For a session built on qb's stream base,
    the registry now asks that base for `account_written()`, `assign_stream_id()` and `assign_quic_ids()`.
    A constructor without an id gets `assign_stream_id()` first. The registry then
    tries `assign_quic_ids()`, falling back to separate `assign_stream_id()` and `assign_connection_id()` calls.
    For a class with no such base, hiding the combined setter can still select the separate ones.
    The built-in framers read the stream's `in()`. Buffered dispatch checks and reports that input's
    `pendingRead()` and consumes it with its `flush()`. In 3.3.0 a different count can reject a complete frame
    or suppress its notification, and a different flush can leave it for a second delivery. The byte write,
    variadic `publish()` and `operator<<` use the stream's `out()`, `pendingWrite()` and `max_write_buffer_size()`.
    In 3.3.0 a different output or count can divert a variadic write or let insertion exceed the limit.
    The program still chooses `Protocol` and its `on(...)` handlers.

  Asking an incomplete class for its bases fails at compile time with a `qb::detail::part` diagnostic,
  for example when the server's class is only declared where the session's disposal is instantiated.
  An inaccessible or ambiguous conversion, or no unique best base among
  different templates, also gives a `qb::detail::part` diagnostic. Two specializations of the same template can
  prevent deduction, leaving the class itself to answer. A name inherited from both can be ambiguous unless
  the class resolves it. These selections use reference conversions and add no object state.

- **A registry assigned another's sessions lets its old ones go outside its table (Huly QB-1284).** `io_handler`'s
  copy assignment assigned the session table, whose own assignment clears it first: an old session's destructor that
  registered a successor under its own id on its server put it back into the slot being cleared, and the clear
  destroyed it -- `registerSession()` had answered a session the registry no longer held. The incoming table is now
  built first, put in place, and the old one let go as a local: an old session's destructor that registers or takes
  out a session acts on the table the registry holds. A copy that throws leaves the registry as it was. The copy
  constructor and a registry never assigned do what they did. Witnessed in `qb-io-test-unit-session-registry`
  (`ARegistryAssignedLetsItsOldSessionsGoOutsideItsTable`).
- **A TCP session ends with its server, and code of the program's that ends the server is the last qb runs on it (Huly
  QB-1284).** A session outlives its server when somebody else owns it: the program (`server.session(id)` is a
  `shared_ptr`), the dispatch it is under, a broadcast. In 3.3.0 it then read the freed server at its next dispatch --
  the peer's close or its next octets, its own `disconnect()`, its inactivity timer --, whether it was still in
  `sessions()` or had been erased, extracted, moved to another server's map or started again on a new socket. The
  server's end now tells each session it registered, and each one put in its map that somebody else holds: its watcher
  and its inactivity timer are stopped, its transport is closed, its `start()` starts nothing more, and
  `on(event::disconnected&&)` is not called, as for the sessions that die with the server. A session in another
  server's map ends with the server it names. The code that may end the server is any the server runs: a message
  handler, `on(event::disconnected&&)` of the session or of the server itself, the `on(Session&)` and
  `on(event::extracted&&)` hooks, a session's destructor, its constructor or its protocol's -- `registerSession()` then
  returns `nullptr`, calls no hook, and leaves the transport it was given as it is --, and the `operator<<` or the
  predicate a broadcast runs: the session being served gets the rest of its operands, no other gets anything. In 3.3.0
  most of these went on to read or write the freed server (AddressSanitizer: heap-use-after-free). A session's
  destructor that runs at its server's end, or in `clear_sessions()`, finds no session in the registry: what it
  broadcasts there goes to nobody; at an erase it finds the others. A session on
  `tcp::client<Server>` is 24 bytes larger (280 on Linux x86-64 with libstdc++), a `tcp::server` 80 (264). What the
  registry needs is held under reserved names (`__registry__`): a server, a session, a client or an acceptor of a
  program that declares a `frame`, a `place` or an `owner_t` of its own, and uses it by its plain name, compiles as in
  3.3.0. Witnessed in `qb-io-test-system-session-close-after-peer` (`ASessionEndsWithItsServer`),
  `qb-io-test-unit-session-registry` and `qb-io-test-unit-program-names`
  (`ATcpServerAndItsSessionUseTheNamesOfTheirProgram`).

- **A connect that has ended leaves no timer on the loop (Huly QB-1284).** `async::tcp::connect()` with a timeout armed
  its deadline, and over several addresses an attempt's share of it, on timers nothing stopped: a connect that succeeded
  at once left one there until its deadline -- a hundred connects with a timeout of a minute, a hundred timers for that
  minute --, and a loop run until it has no more work ran that long. The two are now members of the connector, stopped
  when the connect ends: connected, refused, past its deadline, its loop torn down, its start thrown out of. The
  completion already finds them gone. Witnessed in `qb-io-test-system-connector-timers`.

- **A QUIC client that starts again from each close is told the close of a start whose transport failed under that
  close's handler at a later pass of the loop (Huly QB-1284).** A `connect()` made from the handler of a close the
  endpoint tells, to an address the system refuses at the first datagram -- no route (`ENETUNREACH`); a broadcast
  address (`EACCES`), now that the socket no longer asks for broadcast --, failed its transport inside that
  `connect()` -- or at a send the handler made right after it --, and its close was told by the
  telling under way: in 3.3.0 by recursion, each redial nested in the handler of the close before it, until the stack
  overflowed (a redialer with no limit crashed); later by iteration, and the first `connect()` -- or the loop's pass
  that told the first close -- never returned, every other watcher of the loop waiting, the memory growing. Such a close
  is told at the loop's next pass, by the endpoint's timer armed at once for it: one redial a pass, the loop's other
  watchers served between two, and the program can stop there. The generation such a start begins is that handler's
  until the handler returns: whatever fails first -- the start's first flush, a send made right after --, its close
  waits. The close of a `connect()` the program makes itself is still told inside it, as in 3.3.0, and so is any other
  close a close's handler causes with no start made there -- a class's own `fail_transport()` among them -- or under a
  `close()` it makes, whose timer is set aside; a start whose transport outlives the handler, a server and a program
  that does not start again from a close see nothing change. A `close()` or a start made before that pass tells
  the close that waits: `close()` before it returns, a start once its outcome is known -- the endpoint's own close
  superseded by a backend start that returns, as every own close not yet told. A program that, from each such close's
  handler, starts again and then calls `close()` lets each close go with it, and the telling under way tells them one
  after another in the call that told the first, for as long as the program goes on, as before this release -- where
  3.3.0 recursed; one redial a pass needs the `close()` left out, or made from a later pass.

- **A callable's destructor may register on its token, remove from it or drop its last copy, a small callable's too
  (Huly QB-1284).** In 3.3.0 the callbacks sat in a `std::vector` and a removal moved the last one into the removed
  one's place. On libc++, moving a `std::function` whose callable is small (a closure of 16 bytes or less, nothrow
  copyable) copies the callable and leaves the original to die where it is: the vector's growth, a removal and
  `cancel()`'s final `clear()` ran destructors inside the token while it was half rewritten. A destructor that
  registered on the token lost the registration (a removal on libstdc++: the last one made; a growth) or wrote into the
  storage it ran in (a removal on libc++); one that removed a callback during `cancel()` destroyed an already
  destroyed callable again, a heap-use-after-free. And a callable the state's own destruction destroyed -- the last
  copy dropped, or a live token reassigned -- that reached the token through the object being released found it still
  naming the dying state: a copy, a removal or a `cancel()` through it deleted the state a second time. A callable now
  stays in its slot until it is destroyed there, the slot out of the token's books; the token runs no user code to
  grow, keeps itself alive across a destructor that drops its last copy, and names its new state, or none, before the
  old one goes (`ASmallCallableWhoseEveryCopyRegistersWhenItDiesKeepsThemAllWhenRemoved`,
  `RegistrationsMadeByADeathWhileTheCallbacksGrowKeepIdsOfTheirOwn`,
  `ADeathRemovingALaterCallbackAfterCancelRanItTouchesNothing`,
  `ADeathThatDropsTheTokensLastCopyDuringItsRemovalIsDefined`, `AReassignedTokenCopiedByADyingCallableIsTheNewOne`,
  `ADroppedTokenCopiedByADyingCallableIsEmpty`).
- **A TCP session leaves its server by the key it was registered under (Huly QB-1284).** A session whose class names
  its `id()` is registered under it, as in 3.3.0. There its end asked that `id()` again: a session that gave another since
  stayed in its server, or took out the one registered under the id it now had, and `shared()` gave that one. The key
  is kept beside qb's own `id()` underneath, which stays the one drawn as the session was made: its end takes that
  session out and no other. Case: `qb-io-test-system-program-registry`.
- **A session whose destructor reaches its server is destroyed once (Huly QB-1284).** `qb::unordered_map` destroyed an
  entry's value before it unlinked the node -- in `erase()`, `clear()` and its destructor -- and `io_handler`'s table
  holds a session's last owner where a program erases or clears through `sessions()`, where the server is destroyed with
  its sessions, and where
  `disconnected()` lets go a session nothing else holds. A destructor that ran there and broadcast on its server,
  walked `sessions()` and copied its sessions, or looked itself up met its own `shared_ptr` half destroyed in a node
  still linked, brought it back to life and destroyed the session a second time -- a buffer it owned freed twice, which
  AddressSanitizer reports and glibc aborts on --, in 3.3.0 too; one that registered a successor under its own id was
  refused. And `~io_handler()` destroyed the broadcast's scratch vector before the table, which a destructor that
  broadcast then wrote into. The node map now takes an entry out of the table -- counted out, unlinked -- before it
  destroys its value, as `std::unordered_map` does, in `erase()` and `clear()` and its destructor; `clear()` reads each
  bucket's head again after a destruction. A value's destructor finds the table whole and without its own entry, and
  may erase another entry, or insert one during an erase -- the position that erase returns is then not valid --, in a
  range erase too. An insertion during a direct `sessions().clear()` parts the table from the sessions still to
  die, as the Changed entry of the table says. `io_handler::clear_sessions()` instead
  swaps the old table out and releases it locally: sessions registered by an old session's destructor remain in the
  registry. `~io_handler()` lets its sessions go first, while all of
  the registry lives, and registers nothing from then on: `registerSession()` refuses there as past the cap, `nullptr`
  and the transport closed -- a session a destructor registered would outlive that walk of the table, which must not
  grow under it, and die after what it reaches. Witnessed in
  `qb-io-test-unit-session-registry` (each way a destructor reaches its server, and a successor registered under its
  own id) and `qb-core-test-unit-unordered-map-contract` (`AnEraseTakesTheEntryOutBeforeItDestroysTheValue` and two
  more).

- **A QUIC stream session disposed of sends nothing at its hand-over, whatever its `is_connected()` says, and the
  stream its disposal left unended is ended there (Huly QB-1283).** A hand-over -- the `stream_data` dispatch, a flush,
  a finish -- read a session's disposal behind `!is_connected()` alone: a session type of one's own that still says it
  is connected once disposed of had its whole output written on its stream, and the stream was then left neither reset
  nor finished -- in 3.3.0 every session's output was written, disposed of or not. And a session disposed of outside its
  end that the registry still holds -- one with no server, which hands nothing back at its `dispose()`, a type of one's
  own -- was answered "gone" with its stream left open until a datagram more came for it, where a session with a server
  has that stream reset after the endpoint's next drain. A session disposed of is now left alone at every hand-over --
  nothing of its output leaves, nothing is told twice --, and a stream its disposal left unended is ended there as
  every such stream: the session forgotten, the stream remembered as ended and reset with code 1 -- finished instead
  when its FIN left --, what its input held given back after the reset. A session its end disposed of had its stream
  ended already: nothing more is done. Witnessed in `qb-io-test-unit-quic-adapter`
  (`AHandOverOfASessionDisposedOfThatSaysConnectedSendsNothingAndResetsItsStream`,
  `AFlushOfASessionDisposedOfDirectlyEndsItsStreamAsADisposalLeavesIt`).

- **A QUIC registry's walking close holds no place in its table across the release of a session (Huly QB-1284).**
  `quic::io_handler::clearSessions()`, and `clearSessions(connection_id)` when its index does not know every session (a
  session put in or taken out through `sessions()`, a key it could not list), walked the table and let each session go
  holding the entry after it: a released session's destructor -- the program's code -- that took that entry out of the
  registry made the walk read freed memory (AddressSanitizer: heap-use-after-free). The walks take the keys first, in
  the table's order, then let each session go by its key; with no room for the keys they begin again after each
  release, as many times as they counted sessions. A session a destructor admits while they run outlives the call.
- **A QUIC registry destroyed with its sessions lets them go while all of it lives, and admits nothing meanwhile (Huly
  QB-1284).** `quic::io_handler`'s destructor was defaulted and its session table is its first member: the sessions
  taken out, the streams remembered as ended and the index died before the table let its sessions go, and a session's
  destructor that took a sibling out of the registry, or registered a session, read them freed (AddressSanitizer:
  heap-use-after-free; 3.3.0 had neither the index nor the sessions taken out). The destructor now lets every session go
  in its body, in the order the table's own destruction let them go (its slots in ascending order, each slot's chain
  from its head), taking the slot's head again after each release -- nothing allocated, no place held across a
  release; an erase never rehashes --, with no frame of the facade's endpoint: the endpoint is the object being
  destroyed, or a base of it, and none of its frames could stop a second destruction of it, undefined before any frame
  is read; a class deriving from the registry before its endpoint keeps a destruction that reads nothing of the dead
  endpoint, as in 3.3.0. From then on nothing is admitted: `registerSession()`, `register_stream_session()`, the
  facades' `__open_stream_session__()` and the data for a new stream answer `nullptr` for a key not registered, nothing
  constructed; a session taken out is not kept, nothing is listed. A program whose sessions' destructors do not reach
  the registry sees what it saw: each session destroyed once, in the same order, no callback added or taken away,
  nothing allocated. Witnessed in `qb-io-test-unit-quic-adapter`
  (`QuicRegistryEnd`) and `qb-io-test-unit-quic-close-alloc` (the order with every allocation refused).
- **A QUIC stream's stop of its own reading is told once, and nothing follows the whole close of its own reset (Huly
  QB-1284).** ngtcp2 calls the `stream_stop_sending` callback for the code a call of ours passed, and the native
  backend told it again after `stop_stream()` and `reset_stream()` had told it: in 3.3.0 a `stream_closed` handler
  received two `stop_sending` events for one `stop_stream()`, and a `reset_stream()` told, after the whole close at the
  call, a `stop_sending`, the peer's answering reset and a second whole close. It now receives the stop once, at the
  call, and the reset's whole close once, at the call, and nothing more of that stream: the backend no longer sets that
  callback, and remembers the streams a call of ours reset until ngtcp2 closes them. Witnessed in
  `qb-io-test-system-quic-handshake` (`OurOwnStopIsToldOnceAndNothingFollowsTheWholeCloseOfOurReset`, and
  `QuicStreamResetTest`, which holds that the side that reset tells its whole close once).
- **A QUIC stream is told one whole close, whatever resets it after (Huly QB-1284).** `reset_stream()` told a whole close
  at each call, and a stream that closes in the same read as its last data was told `finished`, then `reset`, when its
  session ended on that data (`disconnect()`): a program that frees or counts at `stream_closed` did it twice. In three
  cases where 3.3.0 told a `stream_closed` with the reason `reset` and the code of the call, the native backend now tells
  nothing: a second reset of a stream; a reset of a stream that has closed; a reset of an id that was never opened. What
  the program had queued on the stream is still dropped. The first reset of an open stream tells its whole close at the
  call, as before, and so does a reset made before the connection exists. Witnessed in
  `qb-io-test-system-quic-handshake` (`AResetOfAStreamThatHasClosedTellsNothingMoreOfIt`,
  `AStreamResetTwiceIsToldOneClose`, `AResetThatTellsNothingStillDropsWhatWasSentThere`,
  `AStreamThatClosesInTheReadItsSessionEndsOnIsToldClosedOnce`).
- **A QUIC `stop_stream()` tells nothing after its stream's whole close (Huly QB-1284).** It told a `stream_closed` with
  the reason `stop_sending` whether or not the stream was still there: a program that had freed the stream at its whole
  close was told one more event of it. In three cases where 3.3.0 told that event with the code of the call, the native
  backend now tells nothing: a stop of a stream that has closed; a stop of a stream `reset_stream()` reset; a stop of an
  id that was never opened. A stop of an open stream is told at the call and the whole close after it, as before: a
  `reset_stream()` made after a `stop_stream()` still tells its own event, the whole close with the reason `reset`.
  Witnessed in `qb-io-test-system-quic-handshake` (`AStopIsToldBeforeTheWholeCloseNeverAfterIt`).
- **A QUIC start whose TLS session OpenSSL could not set up is refused (Huly QB-1284).** The set-up read what some of
  its calls answered and not the others, in 3.3.0 as well: when an allocation of one of those failed, the start went
  on with a session set up in part. A client connected without sending its server name, so a server of several names
  could answer for another; the name a certificate is checked against was not lost, and a client that verifies its
  peer took no other's. A client was told that ALPN had failed, when it had offered no protocol; one left without the
  name to check was told a failed handshake. A server closed on the client, or held a connection that never came up
  until both sides' handshake timeout, 10 s. Now `connect()` throws, as when OpenSSL cannot make the session; the
  error names the call, and a native backend whose start was refused can be started again. A server keeps nothing of
  the connection, and the client's next packet makes it. A client given a server name longer than 255 octets, which
  TLS cannot carry, connected without it: now `connect()` throws. A trust store that does not load still refuses no
  start: the handshake refuses the peers it cannot verify, as before. A refused start leaves no entry of its own in
  the thread's OpenSSL error queue. Witnessed in `qb-io-test-system-quic-native-alloc-failure`
  (`ACallOpensslRefusesRefusesTheStartAndLeavesNothing`, one case a call,
  `WhatTheProgramGaveWrongIsRefusedAndLeavesNoOpensslEntryOfItsOwn`,
  `ATrustStoreAnAllocationRefusedRefusesNoStartAndEveryPeerItCannotVerify`, and, on the event loop,
  `AServersStartRefusedByOpensslEndsInTheLoopAndTheClientsNextDatagramIsServed`).
- **A QUIC `reset_stream()` or `stop_stream()` that an allocation refuses leaves the stream as it was (Huly QB-1284).**
  Both calls acted, then made the event that tells the stream's close, in 3.3.0 as well: when that allocation failed the
  call threw with the stream already reset, or no longer read, and the close it should have told was not. The native
  backend now makes the event and its room first. A call that throws changed nothing, on this side or on the wire, and
  can be made again. Witnessed in `qb-io-test-system-quic-native-alloc-failure`
  (`AResetOrAStopThatAnAllocationRefusedLeavesTheStreamAsItWas`), every allocation of both calls failed in turn.

- **A QUIC server's stream open names its connection: an id it holds no connection for throws, and the stream is
  opened on no other connection (Huly QB-1284).** On a server, `open_bidirectional_stream(id)` and
  `open_unidirectional_stream(id)` open on the peer `id` names, and id 0 names the sole connected peer. A peer told
  `connected` and not yet told closed takes the open -- inert once that connection is closing or draining: nothing of
  the stream is written. Any other id throws `std::runtime_error`, "Cannot open a QUIC stream on an unknown
  connection", whatever the number of peers, and the native backend's own `open_stream(id, direction)` throws the same
  for an id it holds no connection for. In 3.3.0 the native backend answered such an id by its rule for id 0: holding
  one connection, it opened the stream on that connection and spent one of its stream credits -- the handle returned
  carried the id asked for, and nothing sent through it was written --; holding two or more, it threw. Witnessed in
  `qb-io-test-system-quic-handshake` (`AnOpenForAConnectionTheListenerNoLongerHoldsIsRefusedNeverOpenedOnAnotherPeer`,
  `APeerThatClosesInItsHandshakesBatchTakesAnOpenInertWhileTheListenerHoldsIt`).

- **On a QUIC client, an id that is neither 0 nor its connection's own names nothing (Huly QB-1284).** A client has
  one connection, named by 0 or by its own id. The native backend reads the id on a client too: an open for any other
  id throws `std::runtime_error`, "Cannot open a QUIC stream on an unknown connection", and `send_stream_data()`,
  `extend_stream_credit()`, `reset_stream()`, `stop_stream()`, `send_datagram()` and `close_connection()` for such an
  id return having done nothing; an id the same object gave a peer while it was a server is such an id once it is a
  client. In 3.3.0 the native client read no id: each of these calls acted on its one connection whatever id it was
  given. The endpoint checks a server's ids only and hands a client's to its backend: a backend of your own checks
  them itself. Witnessed in `qb-io-test-system-quic-endpoint-loop` (`AClientActsOnNoConnectionForAnIdThatIsNotItsOwn`).

- **A QUIC endpoint whose UDP socket the event loop can no longer watch fails its transport and says so, where it went
  deaf until each connection's idle timeout (Huly QB-1284).** The loop kills such a watcher -- epoll's watch limit or
  ENOMEM, a kqueue registration error, select or poll out of memory, a socket found closed -- by stopping it and feeding
  it EV_ERROR, EV_READ and EV_WRITE. The endpoint of 3.3.0 read only the read and write bits: from a socket still valid
  nothing was read, the stopped watcher was never started again, and every connection stayed silent until its idle
  timeout, nobody told (a client whose socket was closed behind it failed its read and was closed). The kill is now
  read first (EV_UNDEF is still readiness), and the transport fails with `transport_error`, the error what asking the
  socket answers -- ENOMEM for one still valid, EBADF for one gone; WSAENOBUFS and WSAENOTSOCK on Windows -- and the
  text "the QUIC endpoint's UDP socket was refused by its event loop". A client is told its connection's close once. A
  server tells each connected peer's close first, once each, in the order of their connection ids -- a facade clearing
  that peer's sessions before telling it, as for any connection's end --, then its own (connection 0) once; a handler
  that closes the endpoint under those closes is still told the rest, and one that listens again replaces the
  endpoint's own close (the remaining peers' closes are told, not connection 0's). What was queued to write is dropped.
  The backend keeps its connections until the next `listen()` or `connect()` -- which replaces a native backend the
  endpoint made itself, freeing them -- or the endpoint's destruction. Witnessed in `qb-io-test-unit-quic-adapter`
  (`QuicAdapterKill`) and `qb-io-test-system-quic-endpoint-loop` (`QuicEndpointKill`).

- **A QUIC endpoint destroyed from inside one of its own handlers stops the process with a line that says so, where it
  was a use-after-free; `exit()` from a handler still exits (Huly QB-1284).** In 3.3.0 the endpoint's own frames -- the
  drain of its events, a call's scope, a failed transport's close, the hooks after a drain, the facades' registry --
  read the endpoint once a handler returned: an `on(connection_closed)` that destroyed its endpoint was a heap
  use-after-free, a crash or nothing seen by luck. Each such frame now has a mark the destructor sets, and reads it
  first when control returns to it: a frame the program builds -- a call's scope, a `handler_frame` -- is a node of the
  endpoint's chain of live frames and has its own; the frames the endpoint's own functions hold on a stack -- a call, a
  drain, each handler they run -- share their outermost's, so a send links nothing: it sets one pointer and clears it,
  and one made under a handler sets none. Set, one line on stderr (logged at the critical level too where logging is
  built), then `std::terminate()`, in every build, before anything of the endpoint is read. Every dispatch the endpoint
  makes goes through one door, which takes the event by reference: one the endpoint names runs its handler under the
  frame as one built in place does. The facade paths that ran the program's code under no frame now take one: the hook
  `set_backend()` tells, the registry's `clearSessions()` and `unregisterSession()`, a session's own `dispose()`, and
  what `feed_stream_data()` and `drain_stream_output()` run for a facade of one's own. A backend's own methods are
  outside the rule: no code of the program runs under them with qb's backend. A frame that never returns stops nothing:
  `exit()` called from a handler destroys a static endpoint, a heap one a static owns or a `thread_local` one under
  frames that never resume, and the process exits with the status asked and runs its `atexit` handlers, as in 3.3.0. A
  class derived from the endpoint that runs the program's code and then reads its own state takes an
  `endpoint::handler_frame` around that call, or documents that a destruction from that code is undefined behaviour, as
  it was in 3.3.0. A frame spans no suspension: a `handler_frame` kept across a `co_await` stops the process as it ends
  if the endpoint was destroyed meanwhile, from anywhere, and the line then names the suspension. Destroy the endpoint
  after the handler returns: hand it to `qb::io::async::defer()`, or hold it by a `std::shared_ptr` that one holder
  keeps across the dispatch. Witnessed in `qb-io-test-unit-quic-adapter` (a destruction under each kind of frame, a
  derived class with its frame, `AServerDestroyedUnderAHelperItsOwnCodeCallsIsRefused`, a call's scope the program
  opened, a call and each drain guard of the endpoint's own, an event told by name, a frame a coroutine keeps across a
  call made meanwhile, and the two idioms) and in `qb-io-test-system-quic-endpoint-static-exit`
  (`QuicEndpointExitFromItsHandlerDeathTest`).

- **A connect whose descriptor the event loop cannot watch is a failed attempt, never a connection, and a TLS handshake
  it meets ends at once (Huly QB-1284).** The loop kills such a watcher -- epoll's watch limit or ENOMEM, a kqueue
  registration error, select or poll out of memory -- by stopping it and feeding it EV_ERROR, EV_READ and EV_WRITE. The
  async connector of 3.3.0 read those bits as readiness: a connect still under way reads SO_ERROR 0 and was delivered
  connected -- an open socket whose connect never completed --, and past the TCP connect the TLS handshake set its
  events on the stopped watcher and waited for ever, or until its deadline. The kill is now read first: before the TCP
  connect is up it fails that attempt and the next address is tried; past it, and in every STARTTLS phase after the
  connect, it is the connect's one final failure, at once. The error is what asking the descriptor answers -- ENOMEM for
  one still valid, EBADF for one closed behind the connector; WSAENOBUFS and WSAENOTSOCK on Windows --, in the thread's
  error and the typed completion's code. EV_UNDEF is no kill. Witnessed in `qb-io-test-system-connector-kill` (a plain
  connect under way, a second address, a TLS connect before and after its TCP connect, STARTTLS in each phase; the
  loop's own kill of a descriptor closed behind the connect, made and read as a failure in every build -- where a build
  with the loop's assertions stops at it (epoll on Linux, poll, kqueue, linux aio, event ports; select, io_uring and
  Windows' epoll kill it), the stop is held as that backend's assertion and the kill is then made on a select loop of
  its own).

- **An accepted connection whose TLS session is refused is aborted, and the listener goes on (Huly QB-1284).** When
  `SSL_new()` or the socket's attach refused the session of an accepted connection, `ssl::listener::accept()` closed the
  connection and returned -1 (`accept(ssock)`) or a socket that is not open, with the thread's error left as it was --
  a leftover the secure acceptor then read --, and OpenSSL's reason stayed queued for the thread's next caller. It now
  logs the refusal with OpenSSL's reason, takes that reason off the queue -- which is left as the thread had it, see
  below --, closes the connection and then sets ECONNABORTED;
  `accept(ssock)` still returns -1, and the secure acceptor (`transport::saccept`) reads that error and goes on with the
  next connection. A listener given no TLS context refuses every connection, and a peer opens them at will: that
  misconfiguration is one line at the critical level, at its first refusal; every later refusal, and a refusal of one
  connection's own (an allocation, an attach), is a debug line. Witnessed in `qb-io-test-system-tls-close-notify`
  (`AnAcceptedConnectionWhoseTlsSessionIsRefusedIsAbortedAndTheListenerGoesOn`,
  `AListenerGivenNoContextLogsItsMisconfigurationOnceAtTheCriticalLevel`).

- **A client socket connects again after a connection that left a TLS 1.2 renegotiation unfinished (Huly QB-1270).** A
  connect made on a `qb::io::tcp::ssl::socket` that has had a connection keeps its `SSL` object, and OpenSSL refuses the
  next handshake of an object whose renegotiation was asked for and never completed: each connect after it failed at its
  first step ("internal error"), as in 3.3.0. Such a connect now takes another `SSL` object, with what the last one
  carried: the program's settings, verify callback and data, and the TLS session to resume. `ssl_handle()` answers the
  new object. It does not have what OpenSSL cannot read back from an object the program configured itself -- its groups,
  an ALPN list (`set_alpn_protocols()`'s is kept), a maximum fragment length, the callbacks of a pre-shared key --: those
  belong on the `ssl::Context`. Certificate Transparency asked for on the object alone is never dropped: OpenSSL copies it
  from 4.1 on, and with an older one that connect is refused. Cases: `AReconnectAfterAnUnfinishedRenegotiation*`
  (`qb-io-test-system-ssl-socket-loopback`).
- **A TLS accept and a TLS client's set-up leave the thread's OpenSSL error queue as they found it, and a session
  OpenSSL could not set up is refused, not used (Huly QB-1284).** `ssl::listener::accept()` attaches the accepted
  descriptor to its new session, and the attach asked that session, which has no BIO yet, for its descriptor: OpenSSL
  queues "BIO routines::passed a null parameter" for that. Every accepted connection left one such entry on the
  acceptor's thread, and nothing removed it on a thread that only accepts and hands the connection over; OpenSSL 3
  reads the queue in `SSL_get_error()`, so a TLS session the program drives itself on that thread read a failure for a
  read that only had to wait. `ssl::attach_socket()` no longer asks a session with no BIO, and what OpenSSL queues
  for an accepted session goes with it: the queue is as the thread had it -- the program's entries and marks where
  they were -- after a connection accepted and after one refused, but what OpenSSL drops itself past the 15 entries
  its queue keeps: over a full queue an entry OpenSSL queues, even one that is taken back, costs the oldest.
  `SSL_set_accept_state()` and `SSL_set_connect_state()` return nothing: with one of their allocations refused, OpenSSL
  queues an error and leaves a session without its record method, and the session's next use -- the attach, a handshake
  step -- read a null pointer inside libssl (3.5 and 4.x): the accepting call, or the client's first step, killed the
  process, as in 3.3.0. The state is now judged by the queue: the accept aborts the connection (`ECONNABORTED`), the
  client's set-up is refused and told (`tls_failure()`), and the socket keeps its session, with what the program set on
  it, for the next set-up: no step is made of it before (`ENOTCONN`). It is judged by what the call
  itself queued, so that an entry the program left fails no sound session, and one a served step left, saying what a
  refused state says, hides no refused one. On a thread whose queue is empty, the ordinary one, no mark is set: the
  accept asks the queue three times and the set-up twice, and when a question finds something the session is let go
  of and made again under a mark -- an accept one allocation of which was refused alone is served by that second
  attempt. Over entries of the program's, each runs under a mark, and the state call under a mark of its own.
  A client's set-up keeps the program's entries and their marks, as 3.3.0 did; refused, the refusing call's entries
  stay above them for the program to read back. The queue is emptied at the connection's first handshake step, as at
  each step, read and write, in 3.3.0 as now. A socket that makes its own verifying context loses the queue at its
  set-up, in 3.3.0 as now: OpenSSL's loader of the system's authorities empties it itself; a program that keeps
  entries of its own there gives the socket a `Context`. A set-up is made a second time only where a second session
  loses nothing -- no session yet, and no setting that is applied once waiting (resumption forbidden, a session to
  resume, OCSP asked for) --; every other one is judged under the mark, where nothing is done twice.
  The raw helpers of `qb::io::ssl` that answer a bool (`set_cipher_list()`, `load_ca_certificates()`,
  `configure_client_certificate()`, ...) are unchanged: their reason is in the queue, for the caller to read.
  Counted (x86-64, g++ 14.2, OpenSSL 3.5.7), on an empty queue: an accept runs 40 354 instructions where 3.3.0 ran
  40 789 -- it no longer pays for the entry 3.3.0 raised and left --, a client's set-up 39 495 where it ran 39 093:
  the 402 are the correction itself, two questions to the queue -- is it empty, what did the state say.
  Witnessed in `qb-io-test-system-tls-accept-queue` (`AnAcceptedConnectionLeavesTheQueueAsItFoundIt`,
  `AnAttachLeavesNothingInTheQueue`, `ARefusedSessionLeavesTheQueueAsItFoundIt`, `NoTlsCallThatSucceedsLeavesAnEntry`,
  `AnOldEntryOfTheProgramFailsNoSoundSession`, `AnEntryAServedStepLeftHidesNoRefusedStateAndFailsNoServedOne`,
  `ASetUpServedCarriesWhatTheProgramSetOnItsSession`;
  `AnAcceptLivesThroughEveryAllocationOpenSslIsRefused` and `AClientSetUpLivesThroughEveryAllocationOpenSslIsRefused`,
  where each allocation OpenSSL makes is refused in turn, alone and with every one after it, over an empty queue and
  over the program's entries) and in `qb-io-test-system-tls-client-setup-queue`, whose cases run on 3.3.0 too
  (`AServedSetUpLeavesTheProgramsEntriesAndItsMark`, `ASetUpOpenSslRefusesLeavesTheProgramsEntriesUnderItsOwn`,
  `ASetUpRefusedOnAContextThatIsNotOkLeavesTheQueueAsItWas`,
  `ASocketThatLoadsTheSystemsAuthoritiesLosesTheQueueInOpenSsl`).
- **A connect to a name that resolves to no address tells an error of its own (Huly QB-1284).** In 3.3.0 the async
  connector set no error there: its completion was handed an empty socket at the next turn of the loop and read
  whatever the thread's last error held by then. The connector now sets it before the completion runs: the resolver's
  answer where that is a system code -- `EAI_SYSTEM`'s error on POSIX, the resolver's own code on Windows --, else
  EADDRNOTAVAIL, an `EAI_*` code having no place in the thread's error; a list of endpoints given empty tells
  EADDRNOTAVAIL. A typed completion and an awaiter's `error()` carry the resolver's answer itself (under Added).
  Witnessed in `qb-io-test-system-connector-async` (`AConnectToAnEmptyHostReachesNoAddress`) and in
  `qb-io-test-system-tls-close-notify` (`ATypedCompletionIsToldWhatTheAwaiterTellsForEveryFailure`).

- **A connect failure met with no failing system call tells an error of qb's own, set where it is met (Huly
  QB-1284).** A connect's error travels in the thread's last error, which every call of the thread writes, and several
  failures made no call of their own -- a TLS setup refused before any handshake (a client `ssl::Context` that is not
  ok, OpenSSL refusing the session object or a pending setting); a STARTTLS negotiation that answered `fail`; the TLS
  socket's public calls with no session, no address to try or a family it does not connect; a socket handed over open
  in one family to a plain or TLS connect or bind of another --, so in 3.3.0 the caller read whatever the thread held,
  0 or an earlier connection's ECONNRESET, and the async connector, reading a would-block the thread held, watched a
  socket no connect was made on until its deadline, or for ever with none. Now:
  - a TLS setup refused before any handshake is recorded -- OpenSSL's reason when it queued one, else
    `qb::io::ssl::error::setup_failed` --, the socket is ended as a failed handshake ends it (shut down, its descriptor
    kept, which `socket.h` now says), and then the thread's error is set to `qb::io::ssl::failure_marker`, so a
    teardown's answer (Windows' `shutdown()`) is never what the caller reads; such a refusal ends a connect over a
    list of addresses, as a handshake's failure does, where the connector went on to the next address and told that
    address's refusal;
  - every -1 of the TLS socket's public calls leaves an error of its own: ENOTCONN with no TLS session
    (`handshake_status()`, `connected()`, `read()`, `write()`), EADDRNOTAVAIL with no address to try, ENOMEM when the
    list of endpoints cannot be built, EBADF for a session whose descriptor is gone -- on Windows WSAENOBUFS and
    WSAENOTSOCK (`qb::io::socket_error_no_memory`, `qb::io::socket_error_not_a_socket`) --; and a connect under way
    tells its own would-block, whatever the TLS setup left (ENOENT with no default certificate file, 203 on Windows for
    every client that verifies);
  - a family refused tells EAFNOSUPPORT;
  - the connector clears the thread's error before each connect step and before each STARTTLS `advance()`: a step that
    set no error is told ECONNABORTED, and a `fail` is told what the negotiator's own failing call left, else
    ECONNABORTED -- a failed connect is never handed an empty code;
  - on Windows a timed blocking connect whose deadline elapsed tells ETIMEDOUT, where `set_nonblocking()` cleared the
    last error and it told 0;
  - the system error is cleared before `SSL_do_handshake()`, `SSL_read()` and `SSL_write()`, so a handshake step or a
    read made again after a failure reads no error it did not write, and a read OpenSSL 4 refuses with nothing queued
    tells the failure the socket recorded first.
  - **Witness.** `qb-io-test-system-connect-fallback`, each case run with the thread's error set to 0, EAGAIN,
    ECONNRESET and ETIMEDOUT before it, and `qb-io-test-system-tls-close-notify`, whose cases run again after an earlier
    call's error (ECONNRESET, ETIMEDOUT, EPIPE among them).

- **A TLS socket's handshake is complete for its own connection only (Huly QB-1284).** In 3.3.0 `ssl::socket` copied
  its handshake's completion in a move and left it set on the socket moved from, and kept it across `close()`: a socket
  moved from, with no descriptor and no session, answered `handshake_complete()` true, and a socket closed with
  `close()` alone and connected again answered `handshake_status()` 1 and `handshake_complete()` true before its new
  peer had said a word, which a connector takes for a connected socket. A move now leaves the source with none, and a
  new connection's setup clears it. Witnessed in `qb-io-test-system-tls-close-notify`
  (`AHandshakesCompletionEndsWithAMoveAndWithAClose`).

- **The core calls no actor it has destroyed, whatever the actor registers as it is removed, and no killed actor ticks
  (Huly QB-1284).** Removing an actor dropped its tick and its handlers first, then ran the hooks of its cancellation
  scope and its destructor: a `registerCallback()` or a `registerEvent()` made there left the core an entry that named
  the destroyed actor, which the next pass ticked, or the next broadcast called. In 3.3.0 an `onInit()` that waits, then
  answers false or throws, with a hook on `context().token()` that registers, reaches it, and so does a destructor that
  registers (AddressSanitizer: use-after-poison); in that hook `is_alive()` still answers true. The entries are now
  dropped once, after the destructor and before the actor's slot is given back. An actor killed while its `onInit()`
  waited for something its cancellation does not wake went on ticking until that wait ended: its tick is now dropped as
  the kill is delivered, and `registerCallback()` does nothing for a killed actor. Witnessed in
  `qb-core-test-system-init-lifecycle` by nineteen cases, thirteen of them red in 3.3.0.

- **A coroutine resumed by its handle after a primitive wait queued it is resumed once, whatever keeps the awaiter
  (Huly QB-1284).** Every timer, socket, channel, synchronization and cancellation-token wait now takes its coroutine
  out of the ready queue as the wait ends. In 3.3.0 a named awaiter such as `auto wait = sleep(1ms); co_await wait;`
  could outlive the next wait. If the owner resumed the coroutine before the drain reached it, the drain resumed it
  again. A sleep of an hour returned at once. With a channel, a lock, a semaphore, an event or `yield_or_cancel()`,
  even a temporary awaiter left the coroutine queued. Each wake now keeps its place on the scheduler that queued it,
  even if another scheduler is current when the wait ends. In the usual order the drain has already popped that
  place and the wait looks nothing up. Witnessed by twenty-six cases in `qb-io-test-unit-awaiter-protocol` and
  sixty-three in `qb-io-test-unit-channel-sync-ops`.

- **A named connect awaiter awaited twice hands nothing the second time (Huly QB-1284).** `connect_awaiter`,
  `connect_with_socket_awaiter` and `starttls_connect_awaiter` returned `std::move()` of their result on every
  `await_resume()`: awaited again after a connect that succeeded, the awaiter answered ready and handed back an ENGAGED
  optional holding a moved-from socket, which `if (!socket)` did not catch. The result is now taken once: an awaiter
  awaited again resumes at once with an empty optional -- a socket that is not connected is never handed back --, and
  its `error()` keeps the first await's failure, else answers `std::errc::invalid_argument`. Witnessed in
  `qb-io-test-system-tls-starttls-upgrade` (`TlsStarttlsUpgrade.ANamedConnectAwaiterAwaitedTwiceHandsNothing`).

- **A URI authority with an empty host and a port has an empty host, and an empty host name is never looked up (Huly
  QB-1284).** RFC 3986 lets a reg-name be empty (section 3.2). In 3.3.0 `qb::io::uri` looked for the port's colon after
  the host's first byte only, so `https://:443/f` read the host ":443" -- an IPv6 family, the scheme's default port --
  and `qbt://:443` the host ":443" and no port. It now reads an empty host and the port 443 for `scheme://:port`, with
  or without a path or a userinfo, and `scheme://:` an empty host and an empty port (the scheme's default). What was
  right reads as before: an empty authority, a bracketed IPv6 host with or without a port, a host with an empty port or
  with one; `uri::authority_form()` refuses a target without a host. An empty host name is now refused before any
  lookup: `qb::io::socket::resolve()` and its siblings -- and through them `tcp::resolve_endpoints()`, the connects by
  name and the async connector -- answer EAI_NONAME for "" instead of handing it to `getaddrinfo()`, which on macOS
  answers it with loopback (127.0.0.1 and ::1), so a URI with an empty host reached the machine's own listeners. A
  connect through such a URI fails, the async connector's with EADDRNOTAVAIL (no address to try); a listen or a bind on
  it is refused as before. Witnessed in `qb-io-test-unit-uri-parse`, `qb-io-test-system-socket-error-paths` and
  `qb-io-test-system-connector-async`.

- **A translation unit that defines `DEBUG` compiles qb's headers, and qb builds where `DEBUG` is defined (Huly
  QB-1284).** A Debug build often defines `DEBUG` -- Xcode's Debug configuration defines `DEBUG=1` --, and in 3.3.0 the
  macro rewrote nanolog's `LogLevel::DEBUG` and every `QB_LOG_DEBUG` that named it: `#define DEBUG 1` then
  `#include <qb/io.h>` did not compile (`expected identifier` at the enumeration, measured with AppleClang 21, clang 22
  and GCC 16), nor did a header that expands `QB_LOG_DEBUG` (`qb/io/async/tcp/connector.h`), nor qb's own sources for
  a parent project that embeds qb with `DEBUG` defined at directory scope. `nanolog.h` declares its levels between
  `#pragma push_macro("DEBUG")` with `#undef DEBUG`, and `#pragma pop_macro("DEBUG")`, so the consumer's macro is its
  own again past the header, and `QB_LOG_DEBUG` and qb's sources name the level through `nanolog::log_level_debug`, a
  constant no macro spells -- the spelling for a translation unit that defines `DEBUG`
  (`readme/6_guides/production_checklist.md`). `qb-io-test-unit-debug-macro-consumer` compiles a unit that defines
  `DEBUG` before `<qb/io.h>`, expands `QB_LOG_DEBUG` and asserts the macro is still `1` past qb's headers, under every
  compiler; `qb-core-test-unit-debug-macro-sources` checks every unit of every library target defined under
  `src/qb`, found at the end of the configure and never listed by hand, for syntax (`-fsyntax-only`, `-Zs` for `cl`
  and clang-cl; no code generated) with its own target's flags, `NDEBUG` taken off and `DEBUG=1` defined; and
  `qb-core-test-unit-debug-macro-scope` holds, on every host, how that check reads each unit's compiler, flags and
  language.

- **`tls_server_end_point()` hashes an RSA-PSS certificate with the digest of its signature, and gives no hash for a
  signature that has no digest (Huly QB-1283).** `qb::io::tcp::ssl::socket::tls_server_end_point()` -- the RFC 5929
  channel-binding value a SCRAM-SHA-256-PLUS client mixes into its proof -- read the hash function in the certificate's
  signature OID (`OBJ_find_sigid_algs`) and took SHA-256 where the OID names none. An RSA-PSS signature names its digest
  in its parameters: a certificate signed RSA-PSS with SHA-384 was hashed with SHA-256, 32 octets, where RFC 5929
  section 4.1 names SHA-384 -- what libpq sends for the same certificate (48 octets, measured with libpq 18.7 and 14.25)
  and what a PostgreSQL 18.7 server computes --, so the two sides of the binding disagreed and the server refused the
  client's proof. The digest is now read with `X509_get_signature_info`, else from the OID. A signature with no digest
  of its own -- Ed25519 is the common case; Ed448, RSA-PSS without parameters and others end the same way -- and an
  algorithm OpenSSL does not know now give NO hash, where both were hashed with SHA-256: RFC 5929 leaves the binding
  undefined there, and libpq and PostgreSQL refuse to compute it, so that value could only end in the server's error. A
  caller that must bind treats an empty value as a refusal. Unchanged: MD5 and SHA-1 are upgraded to SHA-256, and a
  digest OpenSSL has no method for (md2WithRSAEncryption) gives no hash. Witnessed in
  `qb-io-test-system-ssl-socket-loopback` (RSA-PSS / SHA-384 read as 48 octets, Ed25519 and an unknown algorithm read
  as no hash; RSA / SHA-256, ECDSA / SHA-384, MD5 and SHA-1 unchanged).

- **A condition that concerns one datagram no longer ends a UDP object, and a datagram is read whole or dropped, never
  truncated (Huly QB-1284).** A UDP object -- `udp::server`, `udp::client`, any component on `transport::udp` -- serves
  every peer through one socket, and in 3.3.0 several conditions that concern ONE datagram ended it
  (`event::disconnected`) or handed over a datagram that was not whole. A read took 65507 octets, IPv4's largest
  payload, where an IPv6 datagram carries up to 65527: a longer one was truncated in silence on Linux and macOS, and
  refused on Windows (`WSAEMSGSIZE`), which ended the object. A datagram longer than the room under
  `max_read_buffer_size()` was dropped, and then the object ended with `buffer_overflow`. A send its destination
  refused -- unreachable, another family, an AF_UNIX peer gone (`ENOENT`), a firewall's `EPERM` -- ended the object
  for every other peer. An AF_UNIX peer that stopped reading stalled the object: the answer its full queue refused was
  retried at once, for ever, and every answer queued behind it waited. On Windows `udp::socket::init()` turned off one
  of the two ICMP reports a UDP socket delivers in place of a datagram (`SIO_UDP_CONNRESET`) but not the other
  (`SIO_UDP_NETRESET`), and a `udp::socket` made from an `io::socket` turned off neither: the report of an earlier send
  ended the object. Now:
  - **Reads and sends.** A read takes up to `udp::socket::MaxReceivedDatagramSize` (new, 65527, the largest UDP
    payload) and one octet more, to tell a longer datagram -- an AF_UNIX one, an IPv6 jumbogram -- apart. Such a
    datagram, one longer than the room under the cap, and what the system reports of one datagram -- on Windows
    `WSAEMSGSIZE`, `WSAECONNRESET`, `WSAENETRESET`; on POSIX a connected socket's reports of an earlier send,
    `ECONNREFUSED` and its kin -- are taken off the socket and dropped, the read answering `qb::io::ErrDatagramDropped`
    (new, `-3`), and the async components read on. A send the system refuses for its datagram -- its size, its
    destination, the network -- retires that datagram, `write()` answering `ErrDatagramDropped`, and
    the queue goes on; so does, on POSIX, a datagram to an AF_UNIX destination whose queue is full (see Changed).
    On macOS that size is the socket's SEND BUFFER when the datagram is longer than it -- 9216 octets as the system
    gives it over IPv4 and IPv6, 2048 over AF_UNIX (measured, macOS 27) --: `publish()` takes a datagram of 9217
    octets and the send drops it, counted, where 3.3.0 ended the object; `udp::socket::set_buffer_size(n)` raises the
    bound to n, and `udp/socket.h` now says so beside `MaxDatagramSize`.
    A refusal answered to a socket CONNECTED over IP may be the report of an EARLIER send, a port unreachable for a
    datagram already gone: on POSIX it is counted and the datagram that met it is sent once more in the same call --
    it leaves when the peer is back, is dropped when that send is refused for it too, and a peer gone for good costs
    one `write()` a datagram, never a retry (in 3.3.0 the bare transport kept that datagram for its caller's next
    `write()`; a socket that is not connected pays one `getpeername()` at such a refusal; Windows reports at a read,
    unchanged). A datagram that send refuses for itself by ANOTHER error than the report's is a second datagram
    dropped, and counted as one: macOS answers a pending report before it looks at what is sent, so a peer gone, then
    a datagram past the send buffer, are `ECONNREFUSED` then `EMSGSIZE` -- two datagrams, two counts. The same error
    twice is one refusal of the datagram, asked twice: one count.
    `transport::udp::dropped_reads()` and `dropped_writes()` (new) count what was dropped each way; `dropped_writes()`
    counts a late report and a raw build the transport refused too (below). A write pass of
    an async object writes what is queued, 64 datagrams at most, whatever their destinations (see "The pace of a
    datagram object", below). A queue's head named to an AF_UNIX destination is written without waiting for a
    writability (the transport tells its loop: a question of qb's own, no API), a pass asked of the loop at its next
    iteration for what a pass or a publication outside a dispatch left queued; a head kept for a would-block is tried
    again later, at a bounded rate (see Changed), and nothing of it is asked of the loop by an object that is not
    started. For a caller of
    `transport::udp::read()`: a datagram longer than the room under the cap reads `ErrDatagramDropped`, no longer
    `ErrBufferLimitExceeded`, which a read still answers when the buffer already holds more than the cap;
    `MaxDatagramSize` keeps 65507, the largest datagram `transport::udp` sends. `udp::socket::init()` and the
    conversions from `io::socket` turn both Windows reports off.
  - **Names.** `transport::udp` and `udp::socket` are classes a program builds its own on, and both gain members
    since 3.3.0. Three are public, new API: `transport::udp::dropped_reads()`, `dropped_writes()` and
    `udp::socket::MaxReceivedDatagramSize`. Every other one is private. **For an application:** inside a class built on either, a BARE call to a function of the program's own
    namespace that has one of those names -- or a bare use of such a variable or type -- now meets the member: a
    private one is a compile error ("is private"), one of the three public ones is taken in silence. Write `::name`
    there, or the namespace's. What the async layer asks of a datagram transport -- whether its head writes on, the
    datagram it is building, what became of an operand -- it asks of `transport::udp` as the base of the object's
    class, and of no other class: a datagram transport of an application's own (`has_reset_on_pending_read`, 3.3.0's
    trait) keeps 3.3.0's behaviour whatever members it has and under whatever names -- `publish()` onto its own
    `out()`, one `write()` a writability, an answer of that `write()` below zero an error --, and a stream object's
    members are never called for a question put to a datagram transport.
  - **What still ends the object.** A failure of the socket itself, its shutdown for sending among them -- `EPIPE`
    (`WSAESHUTDOWN` on Windows, read in MSDN, not run) --, but on Linux for a datagram NAMED to an AF_UNIX destination
    other than the peer the socket is connected to: such a destination answers `EPIPE` too when it shut its receiving
    side, and that datagram is dropped and counted. On macOS an AF_UNIX peer that shut its receiving side answers
    `EINVAL` to every send that reaches it, and the object ends. A connected AF_UNIX datagram object whose peer is gone
    ends at its next send to that peer, named or not; a new socket bound at the path is not the peer. On Linux a
    socket adopted connected to an AF_UNIX peer (`udp::socket(io::socket &&)` and its assignment) sends a datagram
    named to that peer unnamed, through the association: a client that names its server -- as one that read its
    server's answer does -- ends at its first send once that server has exited, as in 3.3.0 (a send refused for its
    destination is otherwise dropped now, above); a server bound at the path again no longer receives what such a
    client sends -- in 3.3.0 it did, and the kernel's refusal of its answer (`EPERM`) ended that server --; and a client
    whose live server's path was unlinked reaches it now, where its named send failed (`ENOENT`) and ended it. A peer
    that took a name after the adoption -- a socket pair's other end -- is learned with `getpeername()` before a
    datagram named to an AF_UNIX destination is sent, one call per such datagram for as long as that peer has no name;
    `udp::socket::write()` stays const and writes nothing of it. The association is the descriptor's: `init()` on a
    socket still open opens nothing, and keeps that descriptor with its peer. A socket the system refused for good -- a write or a
    read that failed for the socket, the loop's kill -- is shut down and closed at the object's end, whoever ended the
    object, and its error is told beside the object's own reason.
  - **The loop's kill.** An error the loop reports for a watcher it stopped (libev's `fd_kill()`: a backend that could
    not watch the descriptor, or found it closed) now ends an `async::io<>`, `async::input<>` or `async::output<>`
    object -- a server's acceptor is an `input<>`: its listening socket closes, and the default log line of its end
    prints the error beside the reason -- on every exit of its dispatch; in 3.3.0 such a watcher was left stopped, the
    object deaf and never told, unless its read failed. The object ends with a failed read's or write's own error (a
    reset read under the kill tells `ECONNRESET`), an end of stream under the kill being the stream's clean end;
    otherwise with `ENOMEM` (`WSAENOBUFS` on Windows) for a descriptor still valid, or `EBADF` (`WSAENOTSOCK`) when
    asking the descriptor its type says it is gone. A valid descriptor that is no socket, a pipe under a file
    transport, ends with `ENOMEM`, and Winsock answers `WSAENOTSOCK` for every handle that is no socket (read, not
    run). A dispatch the loop killed tells no `event::eos` for a queue that holds nothing, and a
    `close_after_deliver()` drain whose last write meets such an error ends with that error and closes its socket.
    One limit: a kill pending when the object is told to `disconnect()` -- by another watcher's handler earlier in the
    same pass of the loop -- merges into that disconnect's own event, which is never a kill: the object keeps its
    socket and is told its reason alone, and a restart on that socket meets the kill then. And an `async::io<>`
    object serves a writability its event carries when its read would block (not for a TLS read that must write
    first): a socket the application shut for receiving (Linux) or for sending (macOS, poll) wrote nothing of what was
    queued, the loop coming back at every pass (3.3.0 the same); it now writes, and a stream object there meets `EPIPE`
    and ends.
  - **Closing.** Closing any socket shuts it down first, as in 3.3.0 -- `qb::io::socket::close()` and its destructor,
    the transport's `close()` --, and `udp::socket::disconnect()` shuts the socket down both ways and leaves it open,
    which its documentation now says (it said it removed the association and closed the socket). On Linux that
    shutdown reaches every holder of a shared descriptor (`dup()`, `fork()`, SCM_RIGHTS, a socket-activation manager),
    whose sends it refuses, and a listener stops listening for all of them (said where `tcp::listener` is
    documented); `close(QB_SD_NONE)` closes without it. macOS and the BSDs take the shutdown of a connected socket
    alone.
  - **Addresses.** An empty destination names no address (`socket::sendto()`): a connected socket sends to its peer,
    where Linux and macOS refused the empty address (`EINVAL`). On macOS and the BSDs, which refuse a destination
    named to a connected socket (`EISCONN`), `udp::socket::write()` sends a datagram named to its peer unnamed, where
    the first answer ended the object; one named to another destination is never sent to the peer. An AF_UNIX path
    names the peer as the system resolves it -- a C string, whatever length it was bound or is sent with. An address a
    system reports longer than an endpoint holds is never read past: XNU reports an AF_UNIX path past `sun_path` whole,
    and no endpoint holds that sender -- `socket::recvfrom()` empties the endpoint and answers `ENAMETOOLONG`,
    `transport::udp::read()` drops the datagram and counts it, and `socket::local_endpoint()` and `peer_endpoint()`
    answer an empty endpoint. A sender reported with no address leaves the endpoint empty.
    `getSource()` is the last DELIVERED datagram's sender: neither a dropped datagram nor a read that would block
    moves it -- `socket::recvfrom()` set the endpoint's length from a length the kernel never wrote, and
    `udp::identity`'s hash and equality read past the address. The datagram branches of the async components are
    compiled for datagram transports only, and the pass asked of the loop neither for a stream nor on Windows.
  - **Witness.** `qb-io-test-system-datagram-own-errors`, `qb-io-test-system-datagram-expression` and
    `qb-io-test-system-datagram-loop` (one source, `tests/io/system/udp/datagram-own-errors.cpp`: the AF_UNIX cases on
    Linux and macOS, the ICMP cases on Windows) and `qb-io-test-system-transport-datagram`.

- **A UDP object's own `publish()` queues no empty datagram, and a datagram transport that is closed forgets the
  datagram it was building (Huly QB-1284).** Huly QB-304's guarantee -- a refused first append leaves no empty datagram
  to send -- did not hold through an async object's `publish(x)` / `object << x` in 3.3.0: `async::io<>::publish()` and
  `async::output<>::publish()` named `out()` again to return it, which on a datagram transport begins a datagram when
  none is pending, so an EMPTY datagram was sent -- after an operand the transport refused whole (past
  `MaxDatagramSize`, or the write-buffer cap), and after a publish refused because the object had ended or was ending,
  or because its queue was at the cap: a handler that called `disconnect()` and then published sent its peer an empty
  datagram, and the record of a publish made to an ended object left when that object was started again. `publish()`
  now names `out()` once, after its admission checks, and begins nothing for a publish it refuses. And a datagram being
  built (`out() << x`, not yet written) is forgotten with the queue that `transport::udp::close()` empties (new: it
  hides `stream::close()`, which is not virtual): on the transport opened again, the next `out() << x` with no
  `setDestination()` nor datagram read in between took what lay there in the emptied buffer for its record -- a
  `std::bad_alloc`, the dropped datagram sent, or a heap over-read sent to the peer (AddressSanitizer's report).
  Reaching it takes an application's own `close()` of a transport with a datagram begun; the async layer's teardown
  never did it. Witnessed in the datagram suites (`tests/io/system/udp/datagram-own-errors.cpp`).

- **A UDP datagram is what is appended for one destination between two seals -- by ONE publish expression on an async
  object -- and leaves whole or not at all; a write buffer with no room for it ends the object with `buffer_overflow`
  (Huly QB-1284).** `transport::udp` of 3.3.0 had no rule for where a datagram ends. An operand an append refused --
  past `MaxDatagramSize`, or past the write-buffer cap -- was left out of a datagram that went on without it:
  `publish("head-", <too long>, "-tail")` sent "head--tail", and a line server's answer
  `*this << "Response to: " << text << Protocol::end` sent the prefix and the end with no text when the text was too
  long. An operand that threw part-way -- `qb::json` with a string that is no UTF-8 -- left a record whose sizes no
  longer described the queue: an EMPTY datagram was sent, then octets no record described. And a datagram had no end in
  time: the answer to the next request of the same peer, while the head was kept for a would-block, went into the
  previous answer's record; under backpressure every publish to one destination went into the last record; and what was
  built before an object ended went out glued to what it published once started again. Now:
  - Through the transport alone (`out() << x`), a datagram is now SEALED by every `write()`, whatever it sends or keeps;
    by a `read()` that delivers a datagram (the answer to it begins its own, even to the same peer); by
    `setDestination()` to another destination (the same one never seals); by a `publish_to()` that queues, and by
    `close()`.
  - Through the transport alone, a build that is refused -- past `MaxDatagramSize`, or past the write-buffer cap --
    leaves its MARK in the queue: a record with no payload, one a build however many operands follow the refused one,
    which `pendingWrite()` counts and nothing ever sends. The `write()` that meets it retires it, counts the build in
    `dropped_writes()` and answers `ErrDatagramDropped`; the next build begins a datagram of its own. So 3.3.0's idiom
    `t.out() << m; while (t.pendingWrite()) t.write();` still loses the refused message alone, with or without a
    `setDestination()` to the same peer before each: its loop reaches the `write()` that seals. Nothing of a refused
    build leaves -- `out() << a << BIG << c`, a named proxy over several statements, several `out()` statements closed
    by one `write()`. An empty queue takes its mark whatever its cap; a queue that holds datagrams takes it under the
    cap only, and past it the build is counted at once. A mark takes nothing of the cap from what is appended after
    it: an answer that fits without it is taken, as in 3.3.0. On an async object the write half of the dispatch
    retires the mark a handler's raw build left, in one write, and `close_after_deliver()` ends over it. A publish
    expression leaves none. **For an application:** after a refused raw build `pendingWrite()` is not 0 until the next
    `write()`, which answers `-3` for it -- a caller that takes every negative answer for the socket's failure reads
    that one first, as for a datagram the system refuses. And the pass that retires a mark and leaves the queue empty
    hands `on(event::eos)`, as the pass that drops a datagram the system refused does: a handler whose only output is
    a refused raw build is handed an `eos` where 3.3.0, which had queued nothing, handed none. `eos` says the queue
    is empty; `dropped_writes()` says whether everything left.
  - On an async object (`async::output<>` / `async::io<>` over `transport::udp`: `udp::server`, `udp::client`) a
    datagram is what ONE publish expression appends -- `*this << a << b << end;`, `publish(a, b) << c;`,
    `publish() << a << b;` -- or one builder held by name during its scope (`auto &&d = publish(); d << a; d << b;`):
    two statements, two events, two handlers are two datagrams. The expression begins by sealing what was open (a raw
    `out()` build a handler left) and ends with itself; the object's end and its `start()` seal too.
  - A datagram leaves whole or not at all: an operand refused -- past `MaxDatagramSize`, past the cap, or once the
    object ends -- or a throw that unwinds the expression or the builder's scope removes it WHOLE, the operands after a
    refusal refused (`EMSGSIZE` for the transport's refusals; a throw rethrown once the datagram is removed); the
    datagrams before it are complete and leave. This replaces Huly QB-304's contract for an operand ("the queue as it
    was") with one for the datagram: as it was before the datagram began. A refusal for the write-buffer cap ends the
    object (`buffer_overflow`) for every operand of an expression, chained ones included, and for the record
    `publish()` with no operand would begin past it; in 3.3.0 an operand the queue had no room for was refused, nothing
    followed, the object stayed connected, and an operand chained to `publish()` passed no admission at all. Past
    `MaxDatagramSize` the object goes on. A datagram object's `on(message)` handler that throws has a raw build it left
    open cut, never sent in part.
  - **Cost.** A publish expression -- `*this << x`, `publish(x)` -- reads the count of exceptions in flight twice, at
    its beginning and at its end: what tells an expression that unwinds from one that ends, and lets a datagram built
    in a destructor during an unwinding leave. One read is 29 instructions and 2.3 ns on macOS arm64 (libc++abi,
    called through its own `__cxa_uncaught_exceptions()`), 32 instructions and 3 to 4 ns on Linux arm64 (the shared
    libstdc++, g++ 14 and clang 22; 21 in a static link); x86-64 and MSVC's runtime are not measured. The forms that build no expression read
    nothing: `publish_to(to, data, size)`, the transport's `publish(data, size)`, a raw `out()` build, each followed by
    `ready_to_write()` outside a handler. Counted by single-stepping whole passes of the loop, user instructions
    only, the smallest of fifteen runs on Linux and of five on macOS, this release against 3.3.0. Linux arm64, g++ 14,
    a static link: a pass with nothing to do, 619 against 598 (the loop and its listener, which every pass below
    pays too); a request read and its answer of one operand written, 1 603 against 1 499 -- 43 the two reads, 13 the
    loop and its listener, 15 the read and its dispatch, 40 the write pass (12 at the loop's entry, 8 in the socket's
    `write()`, which asks whether the socket keeps an AF_UNIX peer's name, the others what seals a datagram at its
    write and retires its head), the expression itself 7 under 3.3.0 --; an answer of four operands, 2 039 against
    1 986; an answer by `publish_to()`, 1 368 against 1 308; one operand and its `write()` outside a handler, 460
    against 401; a write-only object's publish and its pass, 1 465 against 1 358. An answer in two statements is two
    datagrams and two sends where 3.3.0 made one: 2 103 against 1 666. macOS arm64, Apple clang 21: nothing to do,
    625 against 684; a request and its answer, 1 503 against 1 544; four operands, 1 946 against 2 033;
    `publish_to()`, 1 236 against 1 321; a write-only object, 1 335 against 1 350; one operand and its `write()`
    outside a handler, 381 against 312, of which 58 are the two reads; two statements, 1 916 against 1 706.
  - An expression asks its loop for writability for what it took and is still queued, never for an empty queue, never
    for a datagram it cut, and never of an object that is ending. A publish expression must not contain a `co_await`,
    nor an operand that runs the loop (a nested `run()`): its datagram may be split where the loop ran. A build without
    NDEBUG checks the rule -- a debug aid keyed on the loop's iteration count, no guarantee --; a release build compiles
    nothing of the check, and a program whose translation units disagree on NDEBUG is never stopped for it. Await into a
    local first, `auto v = co_await f(); *this << a << v;`, and on an object that reads, save the source before the
    await, or the answer goes to the sender of the LAST datagram read: `auto to = getSource(); auto v = co_await f();
    setDestination(to); *this << a << v;` (`to` a copy); where the destination must stay what it is,
    `publish_to(to, data, size)` then `ready_to_write()`.
  - `publish` on `udp::server` and `udp::client` is the async base's (`using io<_Derived>::publish;`, as
    `async::tcp::client` does): both their bases declare the name, and every unqualified `publish(...)` in a server's or
    a client's own members was an ambiguous lookup. A class of an application's own over an async base and the transport
    writes that using-declaration itself; the transport's is spelled `qb::io::transport::udp::publish(data, size)`. A
    datagram component's `publish()` REFUSES at compile time two arguments that read as the transport's -- a pointer to
    `char` and an integer that is no character type nor `bool`, or an unscoped enumeration: `publish("abc", 3)` would be
    the datagram "abc3" --: write `publish() << text << number`. A text and a character or a `bool` are two operands,
    as on a stream object: `publish("PONG", Protocol::end)`, `publish(text.c_str(), '\n')`, `publish("on=", true)`
    (`signed char` and `unsigned char` are integers, and refused). `char8_t` and `wchar_t` read as characters where the
    dialect has them as types: the headers compile under `-fno-char8_t` / `/Zc:char8_t-`, and under MSVC's
    `/Zc:wchar_t-`, where `wchar_t` is an `unsigned short`, it is a count, and refused.
  - `pipe<char>::put<qb::json>` writes the whole value or nothing, on every transport: what it wrote before a `dump()`
    threw is taken back and the exception rethrown, where a stream's peer read a frame cut in the middle.
  - The transport-level calls end nothing: `out() << x`, the transport's `publish(data, size)` and `publish_to()` answer
    `EMSGSIZE` / `nullptr`, and ask nothing of an async object's loop. What a handler queues through them leaves all
    the same: the write half that follows the dispatch of a message writes every datagram it queued, 64 a pass at
    most, where a handler that queued two datagrams or more had the first written and the others left until the
    object's next read, for ever on a server nobody else writes to (3.3.0 the same). Outside the dispatch of a message nothing asks for them: `ready_to_write()` after them sends what they
    queued. `transport::udp::close()` withdraws, on POSIX, what the object asked of its loop for its queue's head.
  - A write-only object (`async::output<>`, on every transport) that is stopped writes nothing of what is published to
    it until its `start()`: once an `event::eos` had left its watcher watching nothing, its `publish()` and
    `ready_to_write()` started that watcher again for writability, and the stopped object wrote.
  - **Behaviour change (datagram objects).** A datagram built across several statements -- `*this << header;
    *this << body;` -- is now several datagrams: build it in ONE expression, `*this << header << body;`, or one named
    builder, which is one datagram while nothing else touches the object's datagram during its scope. `operator<<` and
    `publish()` of a datagram object return the datagram as it is built (an internal
    `async::detail::datagram_builder`, never copied), no longer the component nor its raw output:
    `auto &&r`, `auto r` and `const auto &r` hold it by name, past a second `<<` as well, and `auto &r = *this << x;`
    or `auto &r = *this << x << y;` does not compile: write `auto &&r`, and what `r << z;` adds goes into the same
    datagram, as it did; `publish(x) << y` admits `y` as it admits `x`. A
    statement of operands the pipe writes -- text, numbers, a CONST `pipe<char>` at any position, a `qb::json` --
    compiles as it did and is one datagram, and a non-const pipe or a pipe rvalue first, ambiguous before on every
    compiler, compiles now. An application's free `operator<<` TEMPLATE for its own type
    (`template <class S> S &operator<<(S &, T const &)`, found by ADL) serves a datagram object again: a const operand
    after the first of a chain -- 3.3.0's octets, in the expression's one datagram --, an operand of `publish()` and
    one chained to what `publish()` returned (both ambiguous in 3.3.0) are given the DATAGRAM being built for their
    stream, and what the operator writes there, one chain or several statements, goes into that one datagram (the
    builder's own `<<` is a member of a base of it: the application's template is the better match for it, as it is
    for the object). A const operand that comes FIRST on the object, `*this << x`, is given the object, as in 3.3.0:
    written `return s << a << b;` its chain is one datagram, as it was (what the chain returns converts to the
    object), and written as statements it publishes one datagram a statement. A NON-const operand or an rvalue for a
    template that takes `T const &` is not portable: first on the object it is ambiguous, as on a stream object; to
    `publish()`, which 3.3.0 did not compile, clang refuses it as ambiguous and g++ takes the template. Pass it const,
    or give the type a `qb::allocator::pipe<char>::put<T>` specialization -- qb's own hook, `qb::json`'s, which every
    position takes on the four compilers --, or format the value first, `*this << to_string(x)`. That put appends to
    the pipe it is given and must not touch the object it is put into --
    no publish to it, no raw `out()` append, no `publish_to()`, no other destination, no `write()`, no read, no
    `close()`: a build without NDEBUG asserts it where the touch is made, a release build checks nothing, and the misuse
    is undefined behaviour. An operand's EVALUATION may do all of that: it runs before the append. A derived class's
    `operator<<` that forwards to its base's publishes each operand as a datagram of its own on a datagram object. A
    stream component's `operator<<` and `publish()` return what they returned. `async::buffered_io<>` says in its
    header what it always required of its derived type: an `out()` that is a plain buffer.
  - **Witness.** The datagram suites (`qb-io-test-system-datagram-own-errors`,
    `qb-io-test-system-datagram-expression`, `qb-io-test-system-datagram-loop`; the cases that built one datagram
    across several statements changed deliberately), the build witness `qb-io-test-system-datagram-spellings` (every
    spelling of `publish` the texts give, and the pairs refused and accepted, as `static_assert`s),
    `qb-io-test-system-datagram-mixed-ndebug` (units that disagree on NDEBUG), `qb-io-test-system-transport-datagram`
    (two cases changed deliberately: QB-304's contract is the datagram's now), `qb-io-test-system-async-bases-framing`,
    `qb-io-test-unit-json-pipe`, `qb-io-test-system-session-json` and `qb-core-test-system-actor-udp-datagrams` (an
    actor that is a UDP object publishes one datagram an event).

- **The pace of a datagram object: its queue no longer grows with its requests, and its last answers leave (Huly
  QB-1284).** A pass of the loop reads one datagram and wrote one. A handler that answers in two statements queues
  two datagrams since this release (one expression, one datagram), and so does one that calls `publish_to()` twice
  (3.3.0 the same): while a request waits at every pass the queue grew by a datagram a request, each answer later
  than the one before, up to `max_write_buffer_size()`, where the object ends for every peer. And a handler that
  answered in several statements, then ended its object -- `disconnect()`, `stop()`, its destruction once the pass has
  returned --, had the first datagram sent and the others kept for a restart, where 3.3.0's one datagram left whole.
  Now a write pass writes ON: every datagram queued, 64 at most (`async::detail::datagrams_a_pass`), whatever their
  destinations, for `async::io<>` and `async::output<>` alike -- what a head named to an AF_UNIX destination already
  had. A handler's answers leave in the dispatch that handed its request over. What a pass leaves on its budget is
  written BEFORE the object reads again, so the queue stays under what ONE request queues, whatever the number of
  requests: the reads are suspended for one iteration of the loop, and the object's own next pass, asked of that
  loop, gives them back before it writes -- a pass an iteration, the loop's other watchers served between two.
  Nothing else has to happen for the object to read again: no writability the system reports (Linux withholds an
  AF_UNIX datagram socket's until its peer has read: two objects at the ends of a socket pair, each with more than a
  pass writes for the other, read each other as in 3.3.0), no datagram left to write (an application may write what a
  pass left itself, in `on(event::pending_write)`: it reads on, and the drain it made is told, `eos`, at the loop's
  next iteration -- 3.3.0 told it when the socket was next reported writable: on Linux, once its peers had read).
  On Windows, where a datagram socket is UDP over IP, the reads wait for the writability the system reports. Only
  while the writes are made: one the socket refuses (a would-block) keeps its head as before, and a `write()` of a
  component's own that takes nothing ends the pass where it is met, called once a pass as in 3.3.0; neither suspends
  the reads. **What a 3.3.0 program sees** of the pace: with more than 64 datagrams queued, its reads one iteration
  later for each pass that ends on its budget, and its answers sooner. An object that is ENDING -- `disconnect()`,
  `stop()` -- writes its whole queue in that last pass: no budget there, the bounds are the write-buffer cap and the
  socket's own refusal. What the socket
  refuses then stays queued for a restart, as before, and is lost with an object that is destroyed instead. An object
  DESTROYED with datagrams queued, neither ended nor stopped first, has sent what its last pass wrote: 64 datagrams at
  most (3.3.0: one).
  - **Witness.** `qb-io-test-system-datagram-loop`: the queue's longest length over IPv4, IPv6 and AF_UNIX, from 1 to
    1000 datagrams a request, by statements, `publish()`, `publish_to()` and raw `out()` builds, to one destination
    and to two; a second watcher's turns between two bursts; the reads under a refusal and under a `write()` that
    takes nothing, from its first call too; two objects on a socket pair with more than a pass writes each way (on
    Linux neither socket is reported writable: the case runs there and says so); a server that writes what a pass left
    itself; an object that closes after it delivers; the three ends, and the mark of a cut build at the head of the
    last pass and of a restart. The cases that pinned one write a pass changed with the rule, the three of
    `qb-io-test-system-destroyed-in-handler` that end an object in `on(event::pending_write)` among them: their
    request now asks for more answers than a pass writes.

- **A datagram object that ended itself sends again on the socket it kept (Huly QB-1284).** A UDP object that ends
  itself -- `disconnect()`, a queue past its cap -- keeps its socket: there is no stream to end and no peer to close
  after. 3.3.0's teardown shut that socket down for sending all the same, as it shuts a stream's down so that the peer
  reads its end, which tells nobody anything on a datagram socket: on Linux a UDP client that `disconnect()`ed and was
  started again on its socket never sent again -- its first write failed and ended it a second time --; on macOS the
  same for an object whose socket is connected to its peer; on Windows, by MSDN (not run), as on Linux. A datagram
  transport is now kept as it is, whatever its socket type. A socket the system refused for good in the dispatch that
  ended the object -- a write or a read that failed for the socket, the loop's kill -- is shut down and closed instead,
  whoever ended the object, and its error is told beside the object's own reason: started again, that object finds its
  transport closed, and `start()` does nothing. The rule is the async base's, so it holds on a STREAM object too:
  - a `close_after_deliver()` drain whose write the socket refused is told that write's error (`EPIPE`...), where 3.3.0
    told a clean end -- reason 0, no error, its output still queued --;
  - a handler that answers, then calls `disconnect()`, its answer refused, is told its reason and that error, where
    3.3.0 told its reason alone;
  - output published to a lingering session ends it with that write's refusal (`EPIPE`) where it ended clean -- over
    TCP, and over TLS, whose write is refused with no system call: the error is cleared before the write, and no earlier
    call's error is told --;
  - a standalone object's connection is then closed at once, where 3.3.0 kept it half-closed in the object;
  - a lingering session asked for a write pass with nothing queued -- `ready_to_write()`, a `publish()` with no operand
    -- writes nothing, watches readability alone and is told no second `eos`, where 3.3.0 told one at every pass of its
    loop, woke the loop at every pass and never ended; it ends at its bound or at its peer's close, as one not asked
    does, and reads what its peer still sends.
  - **For an application.** One that reconnects on a disconnect's `error_code` now reconnects after a drain its peer
    cut short. What declares a datagram transport, `has_reset_on_pending_read`, also means "kept as it is": a STREAM
    transport of an application's that declared it -- 3.2 documented it as a generic hook -- was shut down for sending
    since 3.3; it no longer is, and its descriptor stays in the object, no FIN sent, until the object closes it or is
    destroyed: a stream transport must not declare it.
  - **Witness.** The datagram suites (`tests/io/system/udp/datagram-own-errors.cpp`: six objects, each ended by itself
    and started again on the SAME socket, sending from it and reading there; and `detail::end_transport()` alone),
    `qb-io-test-system-session-close-after-peer` and `qb-io-test-system-tls-close-notify` (the `ALingeringSession...`
    cases).

- **An answer a stream session's handler builds through the raw `out()` leaves whole when the socket takes part of it
  (Huly QB-1284).** The write half that follows the dispatch of a message writes what its handler queued in ONE
  `write()`. For an answer built through the raw `out()` -- neither `publish()` (`*this << x`) nor `ready_to_write()`,
  which watch writability at once -- nothing watched writability: when the socket took PART of it (an answer past its
  send buffer), the rest stayed queued until the connection's next read -- for ever from a peer that reads its answer
  before it sends anything more --, and a `close_after_deliver()` asked at the end of that read (`on(event::eof)`)
  delivered nothing more until the peer wrote again or left (3.3.0 the same: a would-block was watched, a partial send
  was not; a TLS session's write pass watched already). The write pass now watches writability for what it leaves
  queued, on every transport -- the watcher's mask alone, so readability stays what it was --, and the drain goes back
  to readability alone, with its one `eos`. Not for an object that is ending: `disconnect()` stays an abort, and what
  its one write did not take is dropped as before. An application whose handler builds its answer through the raw
  `out()` is the one affected; a write that drains in one call reaches none of it. Witnessed in
  `qb-io-test-system-raw-output-drains` (over TCP, and over TLS as pins, through a session whose `write()` hands its
  socket a bounded part of the queue a call, which makes the partial send on every system).

- **`*this << j` -- a `qb::json` published with `operator<<` on an async io object -- compiles on MSVC (Huly
  QB-1284).** `pipe.h`'s free `operator<<(stream &, const pipe<char> &)` took its pipe as a NON-deduced parameter: a
  candidate for every argument the compiler held convertible to a pipe. MSVC 19.51 holds `qb::json` convertible to one
  -- nlohmann's `from_json` for an array type names `pipe<char>::value_type`, a type only the pipe's PRIVATE base
  `std::allocator<char>` declares, and MSVC does not check that access there --, so `object << j` on an
  `async::output<>`, `async::io<>` or `async::buffered_io<>` object, over every transport, was ambiguous there between
  that operator and the object's own `operator<<` (error C2666); g++, clang and clang-cl compiled it. `pipe.h` now
  deletes the `from_json` nlohmann looks for between a json and a `pipe<char>`, on a compiler that reads that name and
  on no other: a json converts to no pipe there either, and `std::is_convertible_v<qb::json, pipe<char>>` answers false
  as it does everywhere else (MSVC answered true, for a conversion that did not compile). A program that names
  `pipe<char>::value_type`, which MSVC alone accepts, compiles there as before, and so does a program's own `from_json`
  or serializer for a pipe, on every compiler: it is the one that is called. The operator keeps its parameter, a
  `pipe<char> const &`: `std::ref(pipe)`, `std::cref(pipe)`, a class that converts to a pipe it holds, builds or lends
  are sent as before, a program's own `operator<<` for its class, or for a base of it, is preferred as before, and one
  for a class that is incomplete where it is used compiles as before. It leaves out an async io object (one whose class
  is built on an async base of qb's, read from its bases) and the datagram that an expression of a datagram object
  builds: the object's own `operator<<` publishes a pipe operand -- on a stream, the same octets --, and a non-const
  pipe or a pipe rvalue as first operand, ambiguous between the two operators on every compiler, compiles now.
  Witnessed in `qb-io-test-system-session-json` (`*this << j` over TCP), the datagram suites' json cases (`object << j`
  on `async::output<>` and `async::io<>` objects), `qb-io-test-unit-json-pipe` (a json streamed into a `std::ostream` and
  into a class whose `operator<<` is its base's member, which MSVC read as ambiguous; a class derived from the pipe,
  `std::ref(pipe)` and a class that converts to a pipe it holds, builds or lends, or to anything, sent into a stream; a
  program's own operator for a base, and its generic one, beside pipe.h's; an operand and a stream whose class is
  incomplete; the programs that name a pipe's `value_type`), `qb-io-test-unit-json-pipe-own-from-json` and
  `qb-io-test-unit-json-pipe-own-serializer` (a program's own conversion of a json to a pipe).

- **`QB_ENABLE_NATIVE_ARCH` and `QB_ENABLE_LTO`: a check that fails is said as a check that failed, never as a switch
  the compiler lacks (Huly QB-1284).** `cmake/qbCompiler.cmake` asks the compiler about `-march=native`, `-mcpu=native`
  and `-flto` before it adds one, and the check answers no where its try-compile fails or prints a line one of CMake's
  patterns matches -- the switch's own, or one of a flag the user put in the tree's flags. Under
  `-DCMAKE_CXX_FLAGS=-falign-jumps=64` with clang, or `-Wstrict-prototypes` with g++, the three checks failed, the build
  was configured without what the option asked for, and the one line that said why blamed the compiler: "neither
  -march=native nor -mcpu=native is supported", "LTO requested but not supported by compiler". The warning now says
  that the check FAILED -- asked at this configure, or read from the cache --, names the try-compile's log
  (`CMakeConfigureLog.yaml` from CMake 3.26 on, `CMakeError.log` before) and the way through once that log is read:
  `-DQB_HAS_MARCH_NATIVE=ON`, `-DQB_HAS_MCPU_NATIVE=ON` or `-DQB_HAS_LTO_FLAG=ON` configures without asking, and
  `-U<the entry>` or `cmake --fresh` asks again -- or, where a toolchain file, a file CMake includes around `project()`
  or a project that includes qb sets the entry itself, that the way is where it is set. Where the same check of no
  switch at all, asked at that configure, fails too, it says so: the cause is then a flag of the user's. It stays a
  warning: the options are optimizations the build is correct without. The checks themselves are unchanged; with
  nothing foreign in the flags both are granted as before, on Apple clang 21 and g++ 16.

- **A handler that throws no longer terminates the process: the connection it belongs to ends, with
  `disconnect_reason::handler_error`, and an object that serves many peers drops what the throw concerned and goes on
  (Huly QB-1283).** In 3.3.0 `IProtocol::onMessage()`, `AProtocol::onMessage()` and the shipped protocols' overrides
  were `noexcept` and called the io's `on(message)` inside a read loop that was `noexcept` too (`process_messages()` of
  `async::input` and `async::io`, `buffered_io::process_input()`); the write pass and three TLS steps called
  `on(pending_write)` and `on(eos)` under `noexcept` frames, and `with_timeout::on()` called `on(event::timer&)` under
  its own. A handler that threw -- on a malformed request a peer sent, say -- called `std::terminate()`, and every
  connection of the process went with it. Outside those frames a notification handler that threw unwound to the
  listener, skipping what the io's frame does after it, and a QUIC endpoint's event handlers, its creation hook and a
  stream session's `on(eos)` unwound through the backend's event batch, losing every event after it. Now the frame that
  calls a handler contains what it throws, logs it at WARN with its `what()`, and:
  - **a connection ends** -- a stream session, a standalone stream client, a QUIC stream session -- when `on(message)`
    (through any protocol whose `onMessage()` is not itself `noexcept`), `on(pending_read)`, `on(eof)`,
    `on(pending_write)`, `on(eos)` or its own `with_timeout`'s `on(event::timer&)` throws: as if the handler had called
    `disconnect()` with the new reason `disconnect_reason::handler_error` (`-4`) where it threw. A connection that had
    ended before the throw -- by that handler, by the program, or by its peer, whose clean end has the reason 0 --
    keeps that end and its reason. No further message is dispatched and nothing more is published; the frame finishes
    its steps -- its write pass sends what the socket takes of the output queued, and the rest is dropped --, and
    `on(event::disconnected&&)` reads the reason. Ended, not served on: the handler stopped part-way, what it left of
    the connection is unknown, and a peer that can make it throw would make it throw on every message.
  - **a QUIC stream session** that has ended -- a handler that threw, a `disconnect()`, its write bound -- is disposed
    of at its next hand-over (the `stream_data` dispatch it ended in, a flush, a finish): what it still had queued is
    dropped, its stream reset with code 1, and it is not told `on(event::eos)`; in 3.3.0, with output queued it stayed
    registered, its stream open, never told it had ended. Its read bound ends it at once. A session disposed of
    (`buffered_io::is_disposed()`, new) is never handed over again, and `publish()` refuses it. A session its own
    protocol ends -- `close_after_deliver()`, a framing error (`protocol_error`) -- delivers what it published, is told
    `on(event::eos)` and has its stream finished (FIN) when the stream has a half of ours to finish, never reset:
    `close_after_deliver()` never finished a QUIC stream in 3.3.0, and with `disconnect()` an abort it is the one way
    to end one gracefully. A session that finishes itself from its own `on(event::eos)` is not told it again, and
    sends one FIN: in 3.3.0 that finish told `on(event::eos)` again, without end. An `on(event::eos)` that throws
    in that delivery ends the session with `handler_error` and resets its stream. The stream of a session that
    ended, of one whose data an admission refused, or whose open `open_*_stream_session()` refused, is remembered
    (`__is_ended_stream__()`): what the backend still delivers for it is dropped -- never fed to a new session, never
    reset twice, the endpoint's `on(stream_data)` not told. Every byte dropped -- and the input a session still held
    when it ended or its stream closed, and the data an admission refused -- is given back to the peer's credit,
    where each one shrank the connection's window for good. A stream whose session's protocol finished it, on which
    the peer still sends, is stopped at the first data dropped (`STOP_SENDING`, code 0), once. Which half of a stream
    is ours is the endpoint's role (`endpoint::server_role()`, new, protected), not the facade's: a `connector` may
    listen. `open_*_stream_session()` resets the stream it opened when no session is registered for it (the cap, a hook
    that removed it or threw), which in 3.3.0 stayed open, its id lost. `flush_stream_session()` says whether the
    session goes on, and `finish_stream_session()` whether a FIN was sent -- one FIN per stream, whoever sends it --
    where both said whether a session was found; each keeps the session alive across its hand-over. A send the backend
    refuses ends the session (`buffer_overflow`), its stream reset; what fails after the backend took the data is held
    by the endpoint and goes on from its outermost call, and a layer that must tell the two apart opens a `call_scope`
    around its sends. The native backend counts a chunk, and a DATAGRAM, once it is queued -- an allocation that fails
    queuing it takes nothing -- and logs what its own drain throws after the data was taken, the attempt left due for
    the next drain; what ngtcp2 took in a write is recorded before its packet is built, so an allocation that fails
    building it loses that packet to ngtcp2's loss recovery.
  - a session of qb's own stream-session base (`quic::stream_session`, `quic::client`) carries what only the registry
    knew of its stream: that it is gone, and that its FIN went out. A close of one half -- the peer's reset of its own,
    a stop of our read -- leaves our sending half to whoever still holds the session; the backend says which close is
    of one half (`backend_event::one_half`, `event::stream_closed::one_half`, new), and a backend that does not say it
    has every close read as whole, as before. The registry keeps, weakly, every session it lets go while a half of its
    stream is ours (`__taken_out_count__()`, new, counts them) and tells it when the stream closes whole; data for such
    a stream admits no second session. A session held past its registry's entry whose stream is gone sends and takes
    nothing more (`publish()` and `operator<<` refuse it); one left unended -- dropped by its holder, or disposed of
    outside its end -- is settled after the endpoint's next drain of its events. qb's facades settle at
    `event::drained` (new), which the endpoint dispatches after each drain, then tell it to the class: its own work after
    a drain, sends included, goes in `on(event::drained const &)`; a facade of one's own calls
    `io_handler::__settle_taken_out_streams__()` (protected, new) after its own. An operation that began on a connection
    acts on nothing of it once its transport ended under it (`endpoint::transport_epoch()`, new).
    `io_handler::drain_stream_output()` (protected, for a facade of one's own) returns what it left of the session
    (`quic::detail::stream_end`, `[[nodiscard]]`; it returned nothing), and a facade of one's own calls
    `__admit_stream_data__()`, as the shipped ones do. A stream the transport closes forgets its session without
    `on(event::disconnected)`, which is for an end the session or qb-io made: the endpoint's `on(stream_closed)`
    reports that one.
  - **an object that serves many peers, or reads one stream others write, goes on**: a datagram object (`udp::server`)
    drops the rest of THAT datagram with its protocol's state; a `file_watcher` skips the message and reads on, and its
    raw `on(event::file&)` no longer skips the read of the change it came with; an acceptor's message is ONE
    connection: the accept protocol contains its handler's exception and goes on listening; a timer of its own that
    throws -- an acceptor's, a datagram object's -- leaves it listening, its timer armed again when the handler had
    neither re-armed it nor ended the object. Which objects serve every peer is declared by their transport:
    `transport::udp`'s `has_reset_on_pending_read`, and `accepts_connections` (new) on `transport::accept` and
    `transport::saccept`. A QUIC endpoint goes on: every dispatch it makes holds what it throws, so that every event of
    the batch is drained and the reap (`after_dispatch_events()`) runs, and the first exception goes on once the
    endpoint's OUTERMOST call has done its own work (`endpoint::call_scope`, new and public: a layer with work of its
    own after its calls of the endpoint opens one too); a later one is logged. A call of the program -- a send, a
    reset, a credit, a `poll()`, an open, a registration, a flush or a finish of a stream session -- hears it; a call
    made under a handler never does; under the loop the listener contains it. `close()` always ends before anything
    goes on, and the destructor logs what its close held. An actor that calls an endpoint hears there what an unrelated
    handler threw, and qb-core's fail-stop stops its core unless the call catches it. An `on(StreamSession&)` that
    throws ends that new session and refuses that admission (on the data path its stream is reset with code 1).
  - a server's `on(Session&)` hook that throws ends that session -- registered and started -- with `handler_error`, or
    with the reason the hook ended it with before it threw (both read and set on its io base:
    `disconnection_reason()`, `disconnect(int)`), and `registerSession()` returns `nullptr`, as when the cap refuses:
    the caller -- an acceptor, or an actor that hands sockets over -- goes on.
  - **any other handler the listener calls is a leaf** -- a timer of an object that is not an io, a signal, a directory
    watcher's change: the listener contains it, now logging its `what()`, and the loop goes on; so does the loop for a
    `defer()`ed callable and for a `callback()` or `scoped_callback()` on its timer, whose exceptions were contained
    without a word. Run inline, a `callback()` lets its exception reach its caller, as a direct call does, and a
    `scoped_callback()` contains and logs it. A `make_pipeline` transform or send that threw (the pipeline ends) and a
    saga's compensation that threw (the rollback goes on) are logged too. Each is one WARN line with `QB_WITH_LOGGING`
    (the default; on stdout with `QB_STDOUT_LOGGING` instead; with neither, nothing is written), and throws nothing
    (below). A pipeline that ends otherwise than by `in` closing -- that failure, or its consumer closing `out`
    -- now closes `in` too: its producers are refused (`send()` throws `channel_closed`, `try_send()` and `send_for()`
    return false) where they parked for ever once `in` filled, so a producer that feeds a pipeline whose consumer may
    stop catches `channel_closed`. `noexcept` is dropped from `onMessage()` (an override that keeps it still compiles,
    and still terminates) and from `with_timeout::on()`.
  - the JSON protocols (`json`, `json_packed`) keep their own `try` to the parse alone: a handler's exception there was
    taken for a malformed message -- `not_ok()`, a protocol error, nothing logged.
  - a connection an acceptor's handler did NOT take -- it threw first, or it returned without moving the socket -- is
    closed, where the accepted descriptor leaked, open and its peer never told, for the life of the process.
  - **Witness.** `qb-io-test-unit-protocol-handler-throws`, `qb-io-test-system-handler-throws`,
    `qb-io-test-unit-buffered-io-session`, `qb-io-test-system-async-bases-framing` and `qb-io-test-unit-quic-adapter`.

- **A field that cannot be recorded cuts its log line, and a log statement never waits for memory (Huly QB-1283).**
  The vendored logger (nanolog, `src/qb/vendor/nanolog/`) builds a record in place and queues it without a throw of
  its own. A field the record cannot hold (memory exhausted) or format (its `operator<<` threw an exception derived
  from `std::exception`, or left its stream failed) cuts the line there, and the line is recorded, ending with
  ` [cut: memory exhausted]` or ` [cut: a field could not be formatted]`, where it threw `std::bad_alloc` or the
  field's exception out of the statement -- from a `noexcept` frame, the end of the process --, or recorded a failed
  field cut short and went on. Anything else leaves the statement as before, no handler of the logger entered, and the
  line is not logged: an object of another type a field's `operator<<` throws, which the program's own handler
  receives; the end of its thread, by `pthread_cancel()` or `pthread_exit()`, in a `catch` block too; a structured
  exception under Microsoft's `/EHa`; and what the evaluation of a field's own expression -- the caller's code --
  throws. A line the queue cannot take is dropped and counted, and the next line that can allocate the
  queue's next 8 MiB buffer writes the count as one of that buffer's first lines, at CRIT: in 3.3.0 that allocation's
  `std::bad_alloc` left the queue full for good, and every later log statement, on any thread, spun for ever -- a core
  thread inside its log line, and `Main::join()` never returned. The buffer's records are allocated through
  `operator new`, whose failure throws (the `std::malloc` of 3.3.0 was never checked: the first record was written
  through the null pointer), and the queue's list of buffers allocates nothing. The reset of the index a writer claims
  its slot with is released, and the claim acquires it: relaxed, it let a writer that claimed a slot after the rotation
  read the buffer the rotation had replaced -- by the C++ memory model, on a weakly-ordered processor; no run has shown
  it. A roll of the log file whose next file cannot be allocated or opened (its directory gone) writes on into the
  current one and is tried again 64 KiB further, where it closed the current file first: the `std::bad_alloc` ended the
  program from the writer thread, and a file that did not open took every later line with it, in silence. The
  `QB_STDOUT_LOGGING` fallback puts each statement in a `try`: an exception derived from `std::exception` stays in the
  statement, which cuts the line -- one the evaluation of a field's own expression throws included --, and anything else
  leaves it as before, no handler of it entered. Every cut a throw makes there is marked as the line writers mark theirs
  (`qb::io::cout()`, below); a line cut by the end of its thread has no mark. So a log line whose fields cannot throw --
  literals, numbers, `what()`, qb's own objects -- is safe in a `noexcept` frame. The text a field's own `operator<<`
  writes goes from its stream into the record with no `std::string` made of it, where the standard library's string
  streams have `view()`: such a statement runs fewer instructions than in 3.3.0, its tests for a cut included.
  Witnessed, the allocation failures made through nanolog's test-only hook, in
  `qb-io-test-unit-guaranteed-logger-buffer` (a rotation that cannot allocate, alone and under four producers; a count
  line that cannot be queued; a roll that cannot; one in a process with no descriptor left),
  `qb-io-test-unit-nanolog-record` (a text and a scalar the record cannot hold, a field whose `operator<<` throws or
  fails its stream) and `qb-io-test-unit-stdout-log-fallback`.

- **A full disk no longer makes a log file for each line (Huly QB-1284).** A write the log file refused -- no room left,
  a quota, the process's file size limit -- was counted as bytes, below zero, which read as past every roll size: each
  later line opened a next file, empty, or, where that one could not be opened, ended the log for good. The line is
  dropped and counted now, each one after it costs one attempt, no file is made, and the log says how many are missing,
  at CRIT, where they are, once it writes again -- by itself, or at a last attempt when the logger stops. After a write
  that fails for any reason but a full disk or quota -- the descriptor closed by the program, the file's server gone, an
  input/output error, the size limit of a process that ignores or handles `SIGXFSZ`, the signal that otherwise ends it at
  that write --, a file that holds a line is left for the next one, and the line goes there: one more file at each such
  failure that follows a line written. Witnessed in `qb-io-test-unit-guaranteed-logger-buffer`.

- **The log is written on a descriptor of its own, no longer through a `std::ofstream` (Huly QB-1284).** Two programs see
  it. A `std::codecvt` that the program put in the global locale is no longer applied to the log: its bytes are the ones
  the fields wrote. And a log whose first file is a link to `/dev/null` stays there on macOS, as it did on Linux: once
  the roll size had gone into it, the lines went to a second file, on the disk. A file that is not on a disk is never
  rolled.

- **A global object may log from its constructor (Huly QB-1284).** qb-io opens its default log, `./qb.1.log`, from a static
  object of its own, and with a static qb-io the program's objects are constructed first: a line logged there went
  through a null pointer, and the program ended before `main()`. That line opens the default log now, and is written.
  `qb::io::log::init()` and `qb::io::log::setLevel()` called from such a constructor hold, where the default log and
  the default level replaced them once qb-io's object was constructed. A thread cancelled while its line opens that log
  ends once it is open. Witnessed in `qb-io-test-unit-logger-before-main`, `qb-io-test-unit-logger-before-main-own` and
  `qb-io-test-unit-nanolog-record`.

- **A `NonGuaranteedLogger` writes its newest lines after an overrun (Huly QB-1284).** Once the threads that log had
  passed the writer thread by a lap of the ring, the writer kept its place: it wrote the newest lines first, as if they
  were the oldest, then waited at a slot no line had come back to, and the lines behind it -- the last of a burst, those
  before a crash -- stayed in the ring, at the exit too. A slot says which line it holds now, and the writer goes on from
  the oldest line the ring still holds: the newest lines are written, in order. Passed again while it goes there, it
  starts further, by half the ring at most, and the lines between are lost with those overrun. qb's own logger is a
  `GuaranteedLogger`, which has no overrun. Witnessed in `qb-io-test-unit-nanolog-record`.

- **The logger prints a line's timestamp itself, without `strftime()` (Huly QB-1283).** nanolog's writer thread
  formatted the UTC breakdown of each line's time with `strftime("%Y-%m-%d %T.")`, and `strftime()` is the C library's
  door to the time zone: on macOS the writer thread's first call opened `/etc/localtime` and
  `/var/db/timezone/zoneinfo/posixrules` and closed them (Apple's `strftime()` calls `tzset()`) -- at the process's
  first log line, for a timestamp that is UTC and needs none of it. Every line paid the call, and a program that counts
  its descriptors saw them for an instant, on a thread that was not its own. The fields of qb's own breakdown
  (`qb::safe_gmtime`, integer arithmetic) are now printed directly: the same bytes for every instant of the years 1970
  to 9999 -- `qb-io-test-unit-nanolog-record` sweeps more than 370 000 instants against `strftime()` --, and outside
  those years the text that test pins as written. A clock before 1970 prints its date: the count of microseconds is
  signed, and it was read as unsigned -- one microsecond before the epoch printed the year 586524, and on Windows the C
  library's `strftime()`, which takes no year past 9999, ended the process on it. A year past 9999 is written with all
  its digits. The same test compiles nanolog.cpp with the time-zone functions of the C and C++ libraries renamed to
  names nothing declares, so that a call of one there does not compile.

- **On Windows 11, a process no one sees gets the 1 ms timer resolution qb-io asks for (Huly QB-1283).** qb-io's
  static initialisation asks for it (`timeBeginPeriod(1)`), and Windows 11 does not guarantee a process that is fully
  occluded, minimized or otherwise invisible a resolution finer than the system's default, 15.625 ms, unless the
  process opts out of that power throttling: a process with no window or one no one sees -- a headless server, a CI
  job, a console process left behind another window -- had its request ignored about 3 s into its life, and every wait
  shorter than a tick lasted one from there. Measured on Windows 11 Enterprise LTSC 2024 (10.0.26100) in a process with
  no window and in one whose console window is never shown: from about 3 s on, `Sleep(1)` 15.9 ms and a 1 ms timer of
  the loop 16.0 ms, where they took 1.9 and 2.1 ms in its first moments (a Windows service, in session 0, was not
  measured). qb-io now also takes the process out of the throttling of its timer resolution: it reads the process's
  power-throttling state (`GetProcessInformation(ProcessPowerThrottling)`), sets
  `PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION` in its control mask, clears it in its state mask and writes the
  state back (`SetProcessInformation`): the request is honoured. Where the system answers the read (Windows 11 22H2
  and later) the rest stays as the process had it -- the execution-speed throttling (EcoQoS) left to the system, or set
  by a launcher before the process ran --, and a control mask that holds the bit already is a launcher's explicit
  choice and is kept, nothing written. Where the system does not answer the read (Windows 11 before 22H2), the bit is
  written alone and a launcher's choice is dropped. A process does not start with the power-throttling state of the
  process that created it, so a qb process's children are throttled as any process unless they opt out themselves.
  What it costs: the process holds the 1 ms resolution for its whole life, seen or not -- what Windows 11 meant to
  save; a higher resolution makes the scheduler switch tasks more often and can keep the processor out of its
  power-saving modes. A program that sets its own power throttling after qb-io's initialisation must carry the bit in
  its control mask: Microsoft's documented EcoQoS / HighQoS call
  (`ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED` alone) replaces qb-io's opt-out and hands the timer back to
  the system. One call gives the resolution back on purpose: `PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION` in both
  masks. A Windows that does not know the bit refuses the call and honoured the request anyway (before Windows 11);
  both functions are resolved at run time, so the library loads where they are absent and builds with an SDK that
  lacks them. Witnessed in
  `qb-io-test-system-timer-resolution` (Windows): the process's own state, and children of its own -- one with no
  window and one whose console window is never shown, timed past 4 s into their life; a control that undoes the
  opt-out, by which the test prints `timing half: LIVE` (Windows throttles a process no one sees at that moment) or
  `timing half: VACUOUS` (it does not, and the timing tests nothing of the opt-out -- never a failure); and two whose
  launcher's choices are kept.

- **A pass of the event loop on kqueue reports what is ready, and waits, after a watched descriptor was closed (Huly
  QB-1283).** A watcher stopped before its descriptor is closed leaves the loop the removal of the descriptor's filter
  for its next pass, and that change finds the descriptor gone: no filter on macOS (ENOENT -- XNU drops a descriptor's
  filters at close), no descriptor on FreeBSD and OpenBSD (EBADF), and no filter anywhere once a new descriptor took
  the number (ENOENT). A `kevent()` call whose changes met an error returns that error alone -- XNU, FreeBSD and OpenBSD
  neither scan for what is ready nor wait then --, so the pass reported nothing, not even what was ready on every other
  descriptor: a non-blocking pass returned empty, a blocking one at once, its timer unfired. The kqueue backend now
  makes the call again, with the changes those errors resubmit and the same timeout, while it returns errors alone
  (three times at most); after a call that killed a descriptor -- a change the kernel refused: a number that is not
  open, a kind of descriptor kqueue does not watch -- the calls made again scan without waiting, its `EV_ERROR` told in
  the pass. kqueue is the loop's default backend on macOS and NetBSD; epoll, poll and select were not affected.
  Witnessed in `qb-io-test-system-closed-descriptor-pass` under kqueue, on macOS (a descriptor closed beside a writable
  one; a closed descriptor's number taken again; a blocking pass waiting for its timer).

- **A blocking pass of the event loop on io_uring waits for its deadline after a watcher was stopped or changed (Huly
  QB-1283).** Stopping a watcher submits an `IORING_OP_POLL_REMOVE`, whose own completion -- and the one of the poll it
  cancels -- is posted as soon as it is submitted: the next blocking pass found completions waiting, did not sleep,
  found nothing in them to tell, and ended at once, its timer unfired -- a park that did not park, after every watcher
  a pass stopped or changed (a new event mask, a watcher started again). epoll, poll, select and kqueue wait there. A
  wait that only completions changing nothing ended -- a remove's own, a poll of an older generation -- now waits again
  for the time it has left; a completion that tells something still ends the pass at once. Witnessed in
  `qb-io-test-system-closed-descriptor-pass` (its blocking-pass and ready-descriptor cases).

- **A blocking pass of the event loop on epoll waits for its deadline after a watcher was stopped on a descriptor that
  stays ready (Huly QB-1283).** epoll removes a stopped watcher's descriptor from the kernel's set lazily -- upstream
  libev's `epoll_modify()` skips the removal "on the assumption that the fd is gone anyways" -- and takes it out at the
  event that follows. A descriptor that stays open and ready gave that event at once: the next blocking wait returned
  with it, fed nobody, and the pass ended there, its timer unfired -- a park that did not park, once per such stop. qb
  stops a read watcher on a readable socket by design: a size guard, a suspended reading (`pause_reading()`). The same
  for a descriptor epoll refuses (EPERM, a regular file): the backend's list of them made the pass after the stop
  non-blocking, and that pass took it off and ended. A blocking wait whose events fed nothing now waits again for the
  time left to its deadline, never more than the whole wait; a non-blocking pass, an interrupted wait, and a loop whose
  kernel state must be made again end as before. epoll is qb's default backend on Linux. On Windows, over wepoll, it
  never arose: the last watcher stopped on a socket takes it out of wepoll's set at once (Huly QB-317). linux aio
  (`QB_EV_USE_LINUXAIO`), whose fallback for the descriptors `io_submit` refuses is an embedded epoll set, had the same
  through that set's own poll: fixed there too. Witnessed in `qb-io-test-system-closed-descriptor-pass` (a pipe left
  readable, a regular file; a removal the kernel refuses still ends the pass, after one wait).

- **Windows: a blocking pass of the event loop ends at its timer (Huly QB-1283).** The loop's wait on Windows is
  wepoll's, which took `GetQueuedCompletionStatusEx()`'s own time-out for the end of its wait -- and that call can
  return before its time-out (seen up to 9.3 ms early on a 100 ms one): the pass ended with its timer not due and
  nothing invoked, and `run_once_for()` returned 0 before its cap. Its callers that loop (`run_until()`, `run_for()`, a
  VirtualCore's park) went round once more; one that counted passes, or asserted its timer fired after one, saw it.
  wepoll's wait now goes on, after any return that brought no event, until `QueryPerformanceCounter` -- the clock the
  loop judges its timers on -- reaches its deadline, still one wait of the loop's (a wait after which the loop's kernel
  state is made again still ends the pass, as on every platform); a non-blocking pass reads no clock for it, and a
  timed wait reads the counter once.

- **Windows: `QB_SANITIZE=address` builds with cl in every configuration, and is refused with clang-cl (Huly
  QB-1283).** cl's AddressSanitizer warns C5072 for an object compiled without debug information, an error in
  GoogleTest's own targets, which build with `/WX`: a Release or MinSizeRel build stopped there, nothing linked. Under
  the sanitizer those configurations are now given `/Z7`, and link with `/DEBUG`: without a PDB a report read
  `module+offset` for every frame of qb's, with it each frame names a function, file and line. `/OPT:REF` and
  `/OPT:ICF` are given beside it, since `/DEBUG` alone turns the linker to `/OPT:NOREF /OPT:NOICF`: the binary keeps
  the layout of its configuration -- and so a frame in a function `/OPT:ICF` folded into an identical one may name that
  twin, as in any Release binary of MSVC's. Built and run clean in Debug, Release, MinSizeRel and RelWithDebInfo.
  clang-cl takes the same MSVC options, and nothing linked there either -- CMake links its objects without the
  sanitizer's runtime --; with the runtime named by hand its binaries do not run clean: a later thread's
  `thread_local` initializer writes into storage the MSVC C runtime had poisoned at an earlier thread's exit. The
  configure refuses it, with the reason -- and names `QB_DEBUG_MEMORY` when that legacy alias is what asked for the
  sanitizer.

- **A blocking pass that killed a descriptor tells it without waiting (Huly QB-1283).** A descriptor the backend
  refuses while the loop makes a pass's changes is killed there, its watchers stopped and told `EV_ERROR`: with epoll,
  `epoll_ctl`'s ENOSPC (`fs.epoll.max_user_watches` reached) or ENOMEM on a descriptor that is open, in every build,
  and EBADF, ELOOP or EINVAL in a build without assertions. The pass then slept its whole timeout -- the next timer, or
  the loop's longest wait -- before telling it. The loop now cuts the wait of a pass whose changes killed a descriptor
  (linux aio, which makes its changes inside its poll, cuts its own: below); an `EV_ERROR` callback that starts its
  watcher again on a descriptor still refused has it told again at the next pass (below). Witnessed in
  `qb-io-test-system-closed-descriptor-pass` in a build without assertions, under whichever backend the run selects.

- **A watcher its `EV_ERROR` callback starts again is asked for again (Huly QB-1283).** A descriptor the backend
  refuses is killed: its watchers are stopped and told `EV_ERROR`. One the callback starts again with `ev_io_start`
  alone -- the same descriptor, the same events, no `ev_io_set` -- left the next reify nothing that changed, and the
  backend that had refused it was never asked again: the watcher active and silent for good on Linux epoll, kqueue,
  event ports, io_uring and linux aio (poll and select kept the descriptor in their sets; Windows' epoll removed it with
  its last watcher). The loop now asks the backend again after every kill: a descriptor still refused is killed and
  told again at the next pass, one no longer refused -- epoll's watch limit freed -- is watched. A callback that starts
  its watcher again at every `EV_ERROR` on a descriptor that stays refused is therefore called at every pass, as under
  poll and select: the watcher's stop is the answer to `EV_ERROR`, and qb's own watchers never start again that way.
  Witnessed in `qb-io-test-system-closed-descriptor-pass` in a build without assertions, under epoll, io_uring and
  kqueue (poll and select are its controls).

- **A blocking pass of the event loop on linux aio waits for its deadline after a watcher was stopped, and tells a
  descriptor its submission killed without waiting (Huly QB-1283).** On the linux aio backend (`QB_EV_USE_LINUXAIO`,
  off by default), stopping or changing a watcher cancels its poll, and the cancelled poll's event, of an older
  generation, ended the next blocking wait at once with nothing to tell, its timer unfired. The pass's changes are
  submitted after its wait is sized, so a descriptor refused there -- `io_submit`'s EBADF in a build without
  assertions, or epoll's ENOSPC or ENOMEM in the EINVAL fallback, in every build -- was killed and then waited for. An
  event that tells nothing -- one of an older generation, found in the ring as the pass begins or waking it, or a poll
  of the fallback's embedded epoll set that feeds no watcher -- no longer ends the pass: it waits, or waits again, for
  the time it has left. An interrupted wait still ends it, and a kill at submission cuts it. One pass still ends at
  once with nothing told, as in libev: the one that regrows linux aio's ring (EAGAIN), or that switches to epoll alone
  when no new ring can be had.

- **An interrupted wait of the event loop's select and kqueue backends waits for the time left (Huly QB-1283).** Both
  retry a wait a signal interrupts, up to 255 times, and each retry re-armed the whole timeout: a handled signal of a
  shorter period than the timeout -- a profiler's SIGPROF, an interval timer's SIGALRM -- kept the wait from
  completing, and the pass returned about 255 periods late (7.7 s for a 0.4 s timer under a 30 ms signal); kqueue is
  the default backend on macOS and NetBSD. A retry now waits for the time left to the deadline the wait was sized
  against -- the loop's own time plus the wait, or, under an io collect interval (`ev_set_io_collect_interval()`), the
  clock read as the wait begins --, never more than the whole wait, whatever the deadline's value (a wall clock at or
  before the epoch gives one of 0 or less). A loop built without a monotonic clock reads the wall clock, which steps
  back: a step is absorbed once, and the pass ends at most one whole wait past the retry that saw it.

- **Under an io collect interval, a pass of the event loop ends at its timer (Huly QB-1283).** Nothing in qb sets one;
  a program that drives the embedded loop itself may (`ev_set_io_collect_interval()`): the loop then sleeps before it
  waits, and the wait that followed was the planned one less the sleep asked for, whatever the sleep took -- a signal
  that cut the sleep short ended the pass that much early, its timer unfired, and a sleep that overran ended it that
  much late. The wait is now what the clock leaves of the planned one. On io_uring such a pass ended early with no
  signal at all: the timerfd its wait arms is absolute, and was armed for the loop's time, which the sleep had left
  behind. And a pass that begins past the interval takes no sleep, which was handed on as a negative one: a loop built
  without a monotonic clock (qb's has one) read that pass's own wait as a clock jump, moved its timers by it and left
  the one due unfired -- upstream libev's defect.

- **A blocking pass of the event loop on io_uring waits for its own deadline, not an earlier pass's (Huly QB-1283).**
  The backend arms its timerfd again only for an earlier deadline, so a pass an event ended leaves it armed for that
  pass's timer; when that timer was stopped or pushed back since -- an idle timeout each request moves --, the next
  blocking pass ended at the standing deadline, nothing told and its own timer unfired: a park that ended early, once
  per such deadline (upstream libev's rule). A pass now waits for its own deadline: the timerfd's expiry never ends it
  by itself, and one that came early has the wait made again for the time left, the timerfd armed for it -- a
  `timerfd_settime()` and an `io_uring_enter()` on that path alone; a non-blocking pass makes no system call more.

- **`qb::io::cout()` and `qb::io::cerr()` mark every cut (Huly QB-1283).** A writer an exception left -- its statement,
  or its scope, unwound by a throw since it was built: a field's `operator<<`, say -- or whose stream failed (an
  inserter could not insert, and every insertion after it, the newline too, did nothing) wrote the start of a line
  unended, which the next line written continued. It writes what it holds, then marks the cut: its unended last line
  ended with ` [cut]` and a newline, or, when the cut left no line unended -- nothing written yet, or a newline last
  --, the line `[cut]` of its own. The text and its mark are one string, written by one insertion: one write of the
  standard stream's buffer, which no other writer of that stream outside qb's lock (`printf`, a direct `std::cerr`)
  can land in the middle of -- what writes to the descriptor itself, a sanitizer's report, still can. A writer built
  in a destructor an unwinding runs writes as before, and one a second throw cuts there is marked. A statement a
  coroutine left mid-way -- its frame destroyed while suspended --, or a writer that lives across a suspension and
  dies under another unwinding, is not told apart. Witnessed in `qb-io-test-unit-stdout-log-fallback`.

- **A QUIC endpoint whose transport failed arms no timer and writes nothing after it, and tells its close once (Huly
  QB-1283).** A transport the packet drain's flush failed -- a datagram the system refused at once: no route, a size
  the socket refuses, and now a broadcast address (EACCES: the endpoint's socket no longer asks for broadcast) -- was
  closed (both watchers stopped, the socket closed, `on(connection_closed)` told), and the drain then went on and
  re-armed the timer: at the next PTO -- about a second for a client that never heard its peer -- the probe was written
  on the closed socket (EBADF; WSAENOTSOCK on Windows), the transport failed again and `on(connection_closed)` was
  told again, at every PTO until the handshake's timeout. What holds now:
  - A failed transport is over. The drain stops at a closed socket and drops what is pending there, and nothing is
    armed again; a `close()` after the failure closes nothing of the backend again (a later `listen()` or `connect()`
    starts it anew); nothing the backend reports after it is dispatched; no stream is opened on it
    (`open_*_stream_session()` throws); `stats()` counts no connection and no stream.
  - A transport fails once (Huly QB-1284). A second `fail_transport()` -- protected, the failure a derived class
    reports -- told connection 0's close again, as 3.3.0 told it at each call, on a server and on a client, at the top
    level or from the handler of that close. Until a `listen()` or `connect()` succeeds, a call after the first now
    releases what it may still hold, tells nothing and does not move `transport_epoch()`. Witnessed in
    `qb-io-test-unit-quic-adapter` (`ATransportFailedTwiceTellsConnectionZerosCloseOnce`).
  - A client's failed read fails its transport as a failed write does, once what was read before it is drained -- it
    closed the endpoint, as `close()` does --, and a reconnect from that close's handler is taken. The read takes the
    largest UDP payload, an IPv6 datagram's 65527 bytes: past IPv4's 65507 (`qb::io::udp::socket::MaxDatagramSize`),
    a datagram was truncated on Linux and macOS and ended a Windows client's connection. On Windows what a read
    reports of one datagram -- WSAEMSGSIZE, the ICMP reports WSAECONNRESET and WSAENETRESET -- drops that datagram,
    never a client's transport.
  - A client whose close was told is told nothing more: what the system refuses of what that close left is dropped, a
    failed read releases the socket, and its timer serves no deadline of that backend (one put in place since is
    served).
  - What the backend's own read or timeout throws is held: the drains after it still run, and the timer is re-armed.
    A packet drain that throws arms the timer all the same: what it queued before the failure leaves at the next
    writable event, and a failure that follows a failure is tried again by the timer, no later than a backoff -- 1 ms
    after the second failure of a streak, twice as long at each that follows, 1024 ms at most. A timer pass that held
    a failure and left the backend's deadline in the past is tried again no sooner than that backoff. `close()` holds
    what the backend's close throws, as `close_connection()` does, and writes once more what its first write left
    unsent; a peer that refuses its own costs the others nothing.
  - A server's own close tells the close of every connection it ended, drops what else its batch carries, and leaves
    the endpoint closed; a connection's close after its listener's is told only for a connection that was told
    connected. A client's own `close()` from a handler ends what its batch still carries, as a server's does.
    The closes a `close()` makes are told even when memory runs out under it, by the endpoint's timer if need be, with
    no further call of the program; in 3.3.0 one refused allocation there could leave them untold (Huly QB-1284). A
    peer that cannot be listed under a `close()` is told nothing, neither its `connected` nor what the batch still
    holds of it.
  - A `listen()` or `connect()` on a closed endpoint begins another generation. Each connection a server was told
    connected and not told closed keeps its close -- its backend's, or one made then with the listener's close's
    reason and code --, told once the start's outcome is known, before anything of the new generation and never under
    the handler that started again; the endpoint's own close is superseded by the first backend start that returns,
    and told when none did (the start returned `false`, or threw before its backend started). A `connect()` from the
    handler of a close the backend reported binds again with no `close()` first. A `connect()` or `listen()` from a
    handler the endpoint's own `close()` tells returns `false`, since that close ends what is started under it: defer
    the start (`qb::io::async::defer()`). Only that close refuses one.
  - `transport_epoch()` (new) moves at each end of what the connection ids name -- the transport's failure, a client's
    close, a backend replaced or started again after its close --: what an operation began on one connection acts on
    nothing of the next. `backend_replaced` (new) is dispatched then, `noexcept`, and qb's facades clear their
    stream sessions there. A facade of one's own clears there what it built on the old connections, clears its
    registry at the listener's close, and tells its handlers nothing of an event once `transport_epoch()` moved under
    it. A session type of one's own that the application holds past its connection's end is the application's to
    drop: nothing tells it its stream is gone, and a flush of it acts on the stream of that id of whichever connection
    the id names then.
  - An operation that addresses a connection -- a send, a DATAGRAM, a credit, a reset, a stop, `close_connection()`,
    `close()`'s own close of the backend -- acts only on a backend a start returned on, and opening a stream before
    one throws. `set_backend()` on a live endpoint tells nothing of the old backend's connections: close the endpoint
    first, and `set_backend()` then takes out what the old backend holds as a start does (each server connection's
    close kept and told, the endpoint's own close gone with the replacement; refused the memory to keep them, it leaves
    the peers listed, and each is told its close with the listener's close's reason and code).
  - The native backend tells every close whatever its write meets; closes every connection of a server past one whose
    close failed; writes a CONNECTION_CLOSE on a DATAGRAM its configuration refuses (a transport INTERNAL_ERROR, as a
    stream's queue limit) and on a fatal packet write (INTERNAL_ERROR for an allocation, a qb callback's failure or a
    TLS failure that raised no alert, CRYPTO_ERROR with the alert where one was raised, else the code ngtcp2 infers);
    keeps a close whose event could not be made without allocating, its text cut to 96 bytes at a UTF-8 sequence's
    start, and tells it at the next drain; credits nothing for a stream it opened one-way; and serves every
    connection of a listener's timeout past one that threw.
  - `qb::io::endpoint`'s copy constructor and copy assignment are `noexcept` (a `memcpy`): a QUIC `packet` moves
    without throwing, and a list of them grows without copying each payload.
  - **Witness.** `qb-io-test-unit-quic-adapter`
    (`QuicAdapterEndpoint.AFailedTransportsCloseIsToldOnceWhateverClosesOrDrainsAfterIt`) and
    `qb-io-test-system-quic-handshake`
    (`QuicHandshakeLoopback.AClientWhoseFirstDatagramIsRefusedIsClosedOnceAndArmsNoTimer`: a client of
    255.255.255.255, its close told once, past its first PTO and after its `close()`).

- **A native QUIC backend refuses a second start (Huly QB-1283).** The endpoint replaces after `close()` a native
  backend it made itself; one the caller attached (the constructor, `set_backend()`) it reuses, and the native
  backend's `start_client()` built a new ngtcp2 connection over the first -- which leaked -- keeping the first one's
  queues, offsets and events: the old connection's data could go out, and its events be told, on the new one. A second
  `start_client()` or `start_server()` of a native backend now throws `std::logic_error`: attach a fresh one first. A
  start its own validation refused (an ALPN list, the server's TLS files) opened nothing and does not count: the
  backend can be started again, and a refused server start leaves no server state behind (a client start on that
  backend read as a server). `connect()` and `listen()` close the socket they bound when the backend's start throws,
  so the next attempt binds again, and an endpoint's own backend is made afresh then. A start whose backend started
  stands: when memory runs out in its first flush, `connect()` and `listen()` answer true and the loop makes that flush
  again, where they threw (Huly QB-1284). Witnessed in
  `qb-io-test-system-quic-handshake` (`QuicHandshakeLoopback.ANativeBackendTheCallerAttachedRefusesASecondStart`,
  `AnEndpointsOwnNativeBackendWhoseStartThrewIsReplacedAtTheNextConnect`,
  `ANativeBackendWhoseServerStartItsValidationRefusedConnectsAsAClient` and
  `AListenWhoseStartThrewLeavesItsPortFreeForTheNext`).

- **A flush or a finish of a QUIC stream session made under one of its own sends sends its output once (Huly
  QB-1283).** The hand-over sent the session's output and freed it only once the send returned. A hand-over of the
  same session that a handler under that send made -- a flush or a finish of it from the ack or the close the send's
  drain delivers -- sent the same bytes again, then freed and reset the output; the outer hand-over then freed them
  past the output's end, and `reorder()` moved a negative length: twice on the wire, then a heap overflow. Each chunk
  now leaves the output before its send, and its buffer goes back to the output when nothing was written meanwhile (no
  allocation per chunk); the output is emptied after the move, even by an output type of one's own whose move copies.
  A session such a hand-over ended is no longer told `on(event::eos)` after its `on(event::disconnected)`. Witnessed
  in `qb-io-test-unit-quic-adapter` (`QuicAdapterServer.AHandOverOfASessionUnderItsOwnSendSendsItsOutputOnce`,
  `AnOutputOfOnesOwnWhoseMoveCopiesIsSentOnce` and `ASessionEndedUnderItsOwnSendIsNotToldEosAfterItsEnd`).

- **A QUIC server-associated stream session that ends forgets itself, not the session its ids name by then (Huly
  QB-1283).** Its `dispose()` handed it back to its server by its ids (`disconnected(connection, stream)`), which
  erased whatever the registry held under them: on a connector that reconnected -- its connection id is 0, its stream
  ids start again -- the new connection's live session, freed, and the pointer `open_*_stream_session()` had returned
  left dangling. It hands itself back now (`io_handler::disconnected(StreamSession &)`, new), and the registry forgets
  it only when it holds it, through the id form, which a facade may still override. A facade that hides the
  object overload still receives the ids. During that callback the registry checks the disposing session's
  identity again before removing that key, including when the callback forwards the ids; the registry object holds
  which session that is, so the check does not depend on which shared library compiled either side. A session type
  with a stream id alone is the id
  forms' connection 0. Witnessed in `qb-io-test-unit-quic-adapter`
  (`QuicAdapterServer.AServedSessionThatEndsForgetsItselfNotTheSessionNowUnderItsIds` and
  `ASessionWithNoConnectionIdIsForgottenByItsOwnFormOfDisconnected`).

- **A core that throws in its first pass no longer refuses the start of a peer still at the barrier (Huly QB-57).** A
  core that fails once it runs stores a runtime marker over the start barrier's ready count, kept apart from every
  startup sentinel so that `Main::start()` does not read it as a start that was refused. The cores had no such care
  for each other: one still waiting at the barrier read the marker as a failed start and left, destroying every actor
  it had built without running a pass -- which core reached the barrier last decided it. A waiting core now takes the
  marker for what it is, a peer's error past the barrier, and runs: `hasError()` reports the error, and the engine is
  the caller's to stop, as after any exception out of a handler. Witnessed in `qb-core-test-system-main-lifecycle`
  (`MainLifecycle.APeersErrorPastTheBarrierDoesNotRefuseACoreStillAtIt`: a hundred engines of two cores, one of which
  throws in its first pass).

- **A QUIC endpoint's socket no longer asks for broadcast (Huly QB-1246).** `qb::io::udp::socket::init()` sets
  `SO_BROADCAST` on every socket it opens, and the endpoint's was one. QUIC runs between two hosts: a client endpoint
  given a broadcast address -- `255.255.255.255`, a subnet's broadcast -- sent its Initial to every host of the local
  network, on Linux, Windows and macOS (seven retransmissions measured on Linux), and waited for its handshake
  timeout; macOS refuses it only when the interface the datagram would leave by cannot broadcast (`EADDRNOTAVAIL`).
  `listen()` and `connect()` now turn broadcast off on the socket they bind: the system refuses that first datagram at
  once (`EACCES`, `WSAEACCES`), and the client endpoint delivers that close inside its own `connect()`, as for any
  address it cannot reach, on every platform. A server never picks a destination, it answers the address a datagram
  came from: its socket does not ask for broadcast either.

- **`start()` and `reset_io_state()` no longer lower the dispatch flag under the read pass that is running (Huly
  QB-1278).** The flag the read pass raises while it dispatches is also the guard that keeps the loop from dispatching
  a component under its own `onMessage()`, and what makes `disconnect_now()` leave its teardown to the end of the
  dispatch. `start()` and `reset_io_state()` of `async::io` and `async::input`, and `buffered_io`'s
  `reset_buffered_io_state()`, zeroed it. Outside a dispatch that write did nothing; from a handler -- a client that
  re-arms itself for its next connection from a reply -- it lowered the flag under the read pass on the stack: when the
  handler then ran the loop -- a synchronous wait --, the component was dispatched again under itself, and a
  `disconnect_now()` disposed of it under its own dispatch. The flag is now the read pass's own, set when it begins and
  cleared when it ends. A handler that re-arms its component is still under its dispatch until it returns: its
  component is not dispatched again before that, a `clear_protocols()` retires the protocols it clears, as under any
  dispatch, and a `disconnect_now()` waits for the dispatch to end.

- **A session whose transport was extracted is no longer dispatched, nor timed out (Huly QB-1270, QB-1248).**
  `io_handler::extractSession()` moved the session's IO object out and erased the session, and left its watcher and
  its inactivity timer as they were. A session nobody else held was destroyed there, and its destructor stopped both.
  One that was still held -- a `shared_ptr` kept across a protocol upgrade -- kept watching a descriptor that was its
  new owner's: the peer's next octets dispatched it, its read of a transport it no longer had failed, and it was
  handed `event::disconnected` on a connection that went on; and at its timer's expiry it ran its timeout and
  disconnected, the server told of a session it no longer had. `extractSession()` now stops the session's watcher
  before the transport leaves, through the base's own `stop()` -- a `stop()` the session declares for something else
  is not called --, and its inactivity timer: the one the session names, a public member type `inactivity_timer_t`
  naming a public base that is a `with_timeout` or has exactly one as a base (one that names a `with_timeout` which is no
  such base is refused at compile time, see Changed; any other member of that name is the program's), else its
  `use<T>::timeout` base, found by its type, else the one `with_timeout` a base template has, found by deduction -- two found, neither is stopped: a session that keeps two names its inactivity
  timer. Any other `with_timeout` the session keeps is left to tick; a private one is out of reach and stays armed.
  Stopped, the timer's duration is gone: `getTimeout()` reads 0, and a holder that restarts the session sets it again.
  A session that stopped its watcher itself in `on(event::extracted&&)` loses nothing: the second stop is a no-op; one
  that re-arms its timer there finds it stopped once the transport has left. Only the IO object leaves, as before:
  input the session had read and not consumed stays in its buffer.

- **A deferred callback that runs the loop no longer waits for ever for what `defer()` delivers: the loop it runs
  drains the deferred queue (Huly QB-1246).** The queue was drained by one drain at a time, and a `run()` reached from
  inside a deferred callback drained nothing. A callback that waited by pumping the loop -- `run_sync()` of an
  awaitable, `run_until()` of a flag, a module's `await()` -- therefore never saw anything delivered through `defer()`,
  which is how qb-io delivers a connect refused at once: `defer([] { run_sync(connect(refused)); })` spun at full
  speed, the queue never empty (so the pump never parked) and never drained. A loop run from a deferred callback is
  now a turn of its own inside that callback's: its drain runs the callbacks queued behind the one that pumps, and
  those queued meanwhile, in queue order, each once; the enclosing drain then runs only what is left of its own
  snapshot, so no callback runs twice and none queued after a drain began is run by it; `clear()` ends every drain on
  the stack. Under a blocking run nothing queued waits on the poll, and the count of blocking runs on the stack is 32
  bits wide (a byte read zero with 256 of them).
  **What a program can see.** A deferred callback B can now run while a deferred callback A is on the stack, as soon
  as A runs the loop -- as a watcher's handler always could under a loop run from a handler. Until now B waited for A
  to return, whatever A did. Code that pumps the loop from a deferred callback and relied on no other deferred
  callback running meanwhile has to protect what it relied on; code that hung there now returns. Such turns nest as
  deep as the callbacks pump: N queued callbacks that each pump the loop are N turns deep on the stack when the last
  one runs, and the stack is the only bound.
  **A break asked while something pumps is kept by the run it is for.** `break_one()` / `async::break_parent()` are
  for the innermost run that only a break ends (`run()` with no flag, `async::run()`). The loop holds a break for the
  `ev_run` in progress only, and a pump begins one at every pass. A callback queued behind one that pumps used to run
  after it, in the run's own drain, where its break ended the run; it now runs inside the pump, where its break would
  be lost at the pump's next pass. So the run keeps the request, and ends -- before it polls again -- once whatever
  pumped has returned to it: a deferred callback of the run, whatever it pumped with; a watcher's handler that pumped
  with the library's pumps (`async::run(flag)`, `run_once()`, `run_until()`, `run_for()`, `run_sync()`,
  `run_once_for()`) or with `EVRUN_ONCE` turns. That also ends the run in orders in which the break was lost before:
  asked by a handler or a callback under any of those pumps, or before one pumped in the same iteration -- a watchdog
  timer that fires under a `run_sync()` now ends the main loop it was armed for. New `listener::relay_break()` is the
  last statement of a pump written by hand over `run(EVRUN_NOWAIT)` in a watcher's handler; without it the run does
  not end when that handler returns: the request stays kept, and is said again the next time the run itself drains a
  deferred callback or one of those pumps returns to it. A run of that kind opened under another is ended by its own
  break alone, and a break the outer one keeps outlives it. A break names no run: a callback queued behind one that
  opens such a run is drained by that run, and a break it asks ends that run. The request is said again only from the
  run that keeps it, and only when the loop holds no break -- read through the embedded loop's new `ev_break_state()`
  (`ev::loop_ref::break_state()`) --, so `loop().break_loop(ev::ALL)` is never narrowed by it. A break still ends the
  `ev_run` it is asked in, as it always did.
  **A listener destroyed by one of its own deferred callbacks** stops the process, on a line that says so, when that
  callback returns: the drain and the `run()` under it are member functions of the destroyed object, and read its
  freed members until now. A callback that ends the process (`exit()`) is not concerned: it does not return. Witnessed
  in `qb-io-test-unit-listener-defer-nested`.

- **A `qb::io::uri` read or parse that cannot allocate is reported as a failed read instead of terminating the process
  (Huly QB-1248).** `uri::parse()` and the constructor and the assignment that take a `std::string` rvalue are
  `noexcept`, and the constructor and the assignment that copy a `std::string` read it through the same `noexcept`
  parse. All of them allocate -- the copy of the text, the query map's buckets and nodes, a key or a value decoded past
  the small-string buffer --, and a `std::bad_alloc` met the `noexcept` boundary and called `std::terminate()`; so did
  `decode()`, `encode()` and `normalize_path()`, all `noexcept`. A read now reports it as it reports a malformed text:
  it leaves a default-constructed uri whose `is_valid()` is false -- `source()`, every component and the query map
  empty --, which keeps its storage for the next read; a failed read whose `source()` is empty, of a text that is not
  empty, is that failure, since a malformed text keeps its text. The copying constructor and assignment throw
  `std::bad_alloc` when the text itself cannot be copied, the assigned uri as it was; `decode()` and `encode()` are no
  longer `noexcept`, and throw it when their result cannot be allocated, as a `std::string` does; `normalize_path()`
  returns `false` with its path as it was, and reads a backslash as a separator where it stands instead of rewriting
  the path first. Under MSVC's debug standard library (`_ITERATOR_DEBUG_LEVEL` above 0), whose `noexcept` string
  constructors and moves allocate a container proxy, a failure there still terminates. Witnessed in
  `qb-io-test-unit-uri-alloc`, which makes every allocation of every reader fail in turn.

- **A generator's frame is aligned for what it holds: `generator<T>` and `async_generator<T>` take cache-line-aligned
  blocks, as `task<T>` does (Huly QB-1246).** C++20 does not align a coroutine frame for what it holds: the frame is
  placed where the promise type's `operator new(size)` puts it -- `::operator new(size)`'s 16-aligned block when there
  is none -- and GCC, clang and clang-cl lay it out from that address as if it were aligned for its most strictly
  aligned member (MSVC realigns it itself). `task<T>`'s promise takes cache-line-aligned blocks from
  `detail::CoroutineFrameAllocator`; the generators' promises had no `operator new`. So a `generator<E>` or an
  `async_generator<E>` of a `qb::Event` -- every event is cache-line aligned -- had its promise, and a generator body
  that kept an `alignas(64)` local across `co_yield` had that local, at 16, 32 or 48 mod 64: undefined behaviour, and a
  segmentation fault wherever aligned vector moves are emitted (an AVX target: `-march=native`, the `release-native`
  preset, a distribution whose compilers target x86-64-v3).
  - **`async_generator<T>`** is resumed by its loop's scheduler, as a task is, and takes `task<T>`'s pool with a
    task's rules: its frame is made and destroyed on its loop's thread (one destroyed on another goes to that thread's
    free list), and it counts in the pool's `live_frames`.
  - **`generator<T>`** is a plain value a program may move to another thread and destroy there, so it takes no pool:
    its `operator new` takes an ordinary block `frame_alignment()` bytes larger and places the frame at its first
    aligned address past the word that keeps the block's own, as MSVC's `_aligned_malloc` does. `frame_alignment()`
    is the cache line, or the promise's own alignment when that is stricter.
  - **Past the cache line**, `task<T>` and `async_generator<T>` take that realigned block too
    (`CoroutineFrameAllocator::allocate_realigned`) instead of a pool block, counted in `live_frames`: a `task<T>` or
    an `async_generator<T>` of an `alignas(128)` value had about half its promises off the 128-byte boundary. At or
    below the line nothing changes: a program of `task<int>`, `task<std::string>` and a 64-aligned `task<T>` builds to
    the same machine code (g++ 14) and the same MSVC 19.51 listing. What no allocator can align is a frame local
    aligned past its promise's alignment: `operator new(size)` is not told it, and GCC, clang and clang-cl give it no
    more than the frame's base.
  - **Witness.** `qb-io-test-unit-over-aligned-promise` keeps 64 frames of each kind alive at once, a small heap block
    between each two, and reads every promise and local address, on g++ 14, clang 19, clang-cl 22 and MSVC 19.51;
    `OverAlignedPromise.GeneratorOfAValueAlignedPastTheCacheLineHasAnAlignedPromise` holds an `alignas(128)` value,
    and `GeneratorSync.AFrameMadeOnOneThreadAndDestroyedOnAnotherBelongsToNeither` holds `generator<T>` off the pool.

- **A coroutine's promise is no longer built from the coroutine's arguments: `generator<T>::next()` returns what the
  body yields, and a `task<void>` taking an `exception_ptr` runs (Huly QB-1246).** A coroutine's promise is
  initialised from the coroutine's arguments whenever that is viable, and the promise types of `generator<T>`,
  `async_generator<T>` and `task<void>` were aggregates, which C++20's parenthesized aggregate initialisation made
  viable on GCC, clang and clang-cl (not on MSVC) whenever the arguments, in order, could initialise their first
  members. A generator whose one argument converts to `T` started with that argument as its value, and `next()`
  returned it without running the body: `single_generator(42)` gave 42 twice, `iota(5)` began 5, 5, 6, and
  `generator<int> f(int n) { co_yield n * 10; }` gave `n` before `10 * n`. An `std::exception_ptr` argument after it
  became the stored exception, which `next()`, the iterator and `async_generator<T>::next()` rethrew though the body
  never threw. A range-for never showed the first, since `begin()` always runs the body to its first `co_yield`.
  `task<void>`'s promise opens on its stored exception: a `task<void>` coroutine whose first argument is an
  `std::exception_ptr` -- an error handler -- was awaited as if it had thrown that exception, and its body never ran.
  The three promise types declare their default constructor now. Witnessed in `qb-io-test-unit-generator-sync`
  (`GeneratorSync.NextReturnsWhatTheBodyYieldsNotAnArgument` and
  `GeneratorSync.AnExceptionPtrArgumentIsNotAStoredException`), `qb-io-test-unit-generator-async`
  (`GeneratorAsync.AnExceptionPtrArgumentIsNotAStoredException`) and
  `qb-io-test-unit-exception-propagation` (`CoroutineExceptionTests.AnExceptionPtrArgumentIsNotAStoredException`).

- **MSVC compiles a `task<T>`, a `generator<T>` or an `async_generator<T>` of a `T` aligned past 64 (Huly QB-1246).**
  MSVC refuses a by-value parameter whose type is aligned past 64 (error C2719; measured with MSVC 19.51 on x64: 8, 16,
  32 and 64 accepted, 128 and 256 refused), and the three promise types took the operand of `co_return` and `co_yield`
  as one, so none of them compiled there for such a `T`. They still take it by value wherever a compiler accepts the
  parameter. Only under cl, for a `T` aligned past 64 (`detail::operand_by_reference<T>`), a `T const &` overload takes
  an lvalue (and a const rvalue) and a `T &&` one the rest: an lvalue copied once and an rvalue never, a move-only `T`
  and a braced aggregate taken, each call as `noexcept` as the by-value parameter made it. The by-value `yield_value` /
  `return_value` is a member template now, since MSVC raises C2719 on the declaration of the parameter even when a
  constraint removes the overload: only a program naming `promise_type::return_value` or `yield_value` itself sees it.
  For every other `T` and compiler, what `co_return` and `co_yield` do is unchanged and compiles to the same machine
  code (g++ 14, -O3; MSVC 19.51's listing differs only in names, labels and an unreferenced helper). Under cl, a `T`
  aligned past 64 -- of which nothing compiled before -- meets five differences from a by-value parameter: a
  non-const lvalue reaches its copy constructor rather than an unconstrained forwarding one; an explicit move
  constructor is used, a copy fewer; a move-assignment that swaps hands the previous value back to the operand; and a
  copy constructor taking `T &`, or an rvalue converting to `T` through conversion functions qualified by value
  category, does not compile. An xvalue or a const local is also moved once less. clang-cl accepts the by-value
  parameter, so cl and clang-cl declare different members for such a `T`: a program must not link objects of the two
  that use one such `T` in a promise. qb's other templates that take a `T` by value -- `shared_task<T>`,
  `channel<T>`, `single_generator`, `iota`, `range`, `repeat`, `repeat_n`, and stream.h's `single`, `repeat_value`
  and `timer` -- still refuse such a `T` on MSVC. arm64 Windows is inferred from x64, not measured. Witnessed in
  `qb-io-test-unit-over-aligned-promise` (its `alignas(128)` frame cases built on MSVC, and the operand cases of the
  three promise types) and `qb-io-test-unit-promise-operands` (the by-value meaning of every operand shape, on g++ 14,
  clang 19, clang-cl 22 and MSVC 19.51).

- **A QUIC endpoint kept in static storage no longer writes into its thread's freed event loop at process exit:
  `close()` no longer arms its timer (Huly QB-1246).** `qb::io::async::quic::endpoint::close()` drained the backend's
  last packets before it stopped its two watchers, and a closed backend still has a deadline, its closing period: the
  drain armed the endpoint's timer for it, a start that `close()` then stopped. `exit()` destroys the main thread's
  `listener::current`, a thread-local, before the objects with static storage, and an endpoint's destructor closes
  it -- again, if the program had closed it already. An endpoint a program keeps there -- an HTTP/3 client, a server
  -- so started its timer on a loop already freed: a g++ 14 Release build ended on `free(): corrupted unsorted
  chunks`, `corrupted double-linked list` or a segmentation fault at exit, and AddressSanitizer reports a
  heap-use-after-free in `time_update`, under `event::timer::start` and `endpoint::arm_timer`. `close()` now holds its
  timer aside while the backend closes, so its drains arm nothing, and gives it back when the close returns: the
  endpoint keeps the registrations it had and connects again on them. A handler that the close tells its connection
  ended cannot start the endpoint again before the close returns -- its `connect()` or `listen()` returns false -- and
  a start it defers with `qb::io::async::defer()` runs once the close returned. Stopping a watcher after the thread's
  loop is gone is safe; starting one is not, and nothing in qb-io guards it (the note on
  `qb::io::async::event::base`). Witnessed in `qb-io-test-system-quic-endpoint-static-exit`: an endpoint with static
  storage run to the exit of a child process -- never connected, with a handshake in flight, connected, closed by the
  program -- and an endpoint that closed connecting again three times on its own timer.

- **A read takes the room left under the read-buffer cap and is refused only when none is left: a cap below 64 KiB no
  longer refuses every read, and a stream that fits its cap is read whole (Huly QB-86).** `qb::io::istream::read()`
  -- the read of every stream transport -- and `transport::stcp::read()` asked for a whole bucket
  (`QB_DEFAULT_READ_BUFFER_SIZE`, 65 536 octets) and answered `ErrBufferLimitExceeded` whenever a bucket did not fit
  under `max_read_buffer_size()`. A cap below the bucket refused EVERY read: a stream given a cap of 1 KiB, or of
  32 KiB, never read an octet, and its session was disconnected with `buffer_overflow` at the first one that arrived.
  And a stream whose buffered input came within a bucket of its cap was refused although the octets waiting fit:
  under a cap of 100 000 octets, the read that followed the 34 465th buffered octet. A read now asks for the bucket or
  the room left, whichever is smaller, never reads past the cap, and is refused only when the buffer already holds the
  cap or more (a cap set under what is buffered); what a read has no room for stays where it was, and is read once the
  protocol has consumed. A cap of `SIZE_MAX` (-1) is still no cap and a cap of 0 refuses every read; `transport::udp`
  and the QUIC stream already refused only what does not fit. A buffer at its cap is refused at the next read
  whatever brings that read, so a peer that ends its stream then ends the session as an overflow (`buffer_overflow`),
  not as a close (`peer_closed`). A TCP read that fills its bucket runs 25 instructions where it ran 29 (arm64,
  Release). Over TLS a record is decrypted whole, so a read with less room than the record leaves the rest inside the
  TLS session, where no readiness of the socket announces it: `async::io` and `async::input` dispatch a started
  component again while its transport holds such octets (`transport::stcp::held_input()` and `last_read_filled()`,
  under Added), as a level-triggered loop does for octets still in a socket -- read when the protocol has made room,
  never for a session that called `stop()` --, and `start()` and `ready_to_read()` ask once for what the transport
  holds, so a session that resumes, or the new owner of an extracted transport, reads it. That needs its protocol in
  place: a `start()` before `switch_protocol<P>()` feeds nothing. `transport::stcp::read()` makes one read of the
  socket. A session sets its own cap (`set_max_read_buffer_size()`, under Added); with a cap of 0 its lingering close
  drains nothing and ends at the first octet that arrives. Witnessed in `qb-io-test-unit-stream-templates` (a cap of
  1 KiB, a cap of one bucket filled exactly, a cap set under what is buffered),
  `qb-io-test-system-secure-transport-loopback` and `qb-io-test-system-tls-text-roundtrip` (octets held inside the TLS
  session, read in order as the buffer is flushed) and `qb-io-test-system-async-bases-framing` (the dispatch for held
  input).

- **`file_watcher::read_all()` returns when its input buffer holds its read cap, instead of reading for ever (Huly
  QB-86).** `read_all()` reads until a read returns nothing. A read the cap refuses returns neither nothing nor a
  failure, and `read_all()` took it for octets read: it read again, was refused again, and never returned -- the
  thread's loop stopped inside it, with every actor of that core. A watched file reached it by growing to within a
  bucket of the cap (200 MB by default) with nothing its protocol frames, and so did an `async::file` given that much
  content its protocol does not frame. It answers -1 now, as for a read that fails: the watcher stops and the file is
  closed. Witnessed by `KernelEvents.ReadAllEndsWhenTheInputBufferHoldsItsCap` (`qb-io-test-system-kernel-events`).

- **A TLS session saved from a connection resumes after that connection is closed (Huly QB-1270).** OpenSSL discards
  the session of an `SSL` object freed while its shutdown state says this side never ended the session, and no qb
  close set that state: `ssl::socket::disconnect()` called no `SSL_shutdown()`. So a session taken with
  `get_session()` resumed while its connection lived, and made a full handshake -- silently -- once the socket was
  destroyed or assigned, after the client's own close and after the server's alike (measured: OpenSSL marks the saved
  session not resumable; TLS 1.3 and 1.2). Every close now records this side's end of the session
  (`SSL_SENT_SHUTDOWN`), with the `close_notify` it sends or without one, and so does a socket destroyed, assigned or
  re-`init()`ed while still connected (which writes nothing). A reset is a socket error, not a TLS one: the session of
  a connection its peer reset resumes too (measured, TLS 1.3 and 1.2). Unchanged, and OpenSSL's own rule: a session
  whose connection ended on a fatal TLS error -- a peer's EOF with no `close_notify` is one -- does not resume.

- **On macOS a shutdown of both directions sends this side's FIN after the peer's: `disconnect()` no longer leaves a
  peer that ended its side first waiting for the end of the stream until the socket is closed (Huly QB-1270).** XNU
  shuts a socket's receiving side first and, once it is shut -- the peer's FIN arrived, read or not --, refuses
  `shutdown(SHUT_RDWR)` with `ENOTCONN` before it shuts the sending side: no FIN leaves (measured on macOS 26, XNU
  12377; Linux and Windows send it). `qb::io::socket::shutdown(QB_SD_BOTH)`, and through it
  `tcp::socket::disconnect()` and `ssl::socket::disconnect()`, now shut the sending side alone where XNU refuses both,
  and succeed as on Linux and Windows; where XNU takes the call it is still the call, and a socket shut with input
  unread sends a FIN, as before. A socket driven directly was affected; the io objects are not: a connection they end
  is shut on its sending side alone, or closed. Witnessed in `qb-io-test-system-tcp-socket-loopback` by
  `TCPSocket.AShutdownOfBothDirectionsAfterThePeersFinSendsOurs` and
  `TCPSocket.AShutdownOfBothDirectionsWithInputUnreadEndsAsTheSystemsOwn`, and on macOS by two cases of
  `qb-io-test-system-tls-close-notify`, with OpenSSL 4.1.0 and 3.5.9 alike.

- **With OpenSSL 4, an `EINTR` or `ENOBUFS` on which OpenSSL ends the TLS session ends the connection:
  `ssl::socket::read()` and `write()` report it as `ECONNABORTED`, never as an error to try again (Huly QB-1270).**
  OpenSSL 4 holds to what `SSL_get_error(3)` says of `SSL_ERROR_SYSCALL` in both majors, "no further I/O operations
  should be performed on the connection": from the failing call on, the session is in OpenSSL's error state, and
  every read or write fails with `SSL_ERROR_SSL`, no system call, and the system error an earlier call left (measured
  with OpenSSL 4.1.0 on macOS: a reset met by a read or a write, an `ENOBUFS` or `EINTR` write of application data, an
  `EINTR` read, a read waiting in a TLS 1.2 renegotiation). An error met by the write of a handshake message it lets
  go on, as OpenSSL 3 does every one of them (3.5.9 on macOS, 3.5.7 on Linux, 3.6.3 on Windows). qb-io makes a read or
  a write again after an error it reads as "try again" -- `EINTR`, and `ENOBUFS` on a write --, so with OpenSSL 4 that
  call failed with whatever error an earlier one left: a read made again directly returned -1 with the `EINTR` it was
  failed with, a "try again" for ever while the descriptor stayed readable, and through the loop the io object ended
  with an unrelated error (`ETIMEDOUT`, measured on macOS). `read()` and `write()` now report such an error, where
  OpenSSL ended the session on it, as the session aborted at the failing call -- read from OpenSSL's error state
  (`SSL_state_string()`), never inferred from its version or from `SSL_in_init()` --: `ECONNABORTED`
  (`WSAECONNABORTED` on Windows), after which no io object makes the call again: it ends the connection at once, and
  `on(event::disconnected&&)` carries that error. A read OpenSSL refuses never reports a "try again" an earlier call
  left, as a write does not either. Where OpenSSL keeps the session nothing changes, and an error qb-io does not try
  again after -- a reset -- still reports its own error, with OpenSSL 4 too. What an application sees with OpenSSL 4:
  an `ENOBUFS` on a TLS write of application data ends the connection -- its peer reads it cut, with no
  `close_notify` -- where OpenSSL 3 lets qb-io write again; a reset ends it as before, and a session saved from it
  still resumes. OpenSSL's socket BIO takes a real `EINTR` for "try again" itself. Witnessed in
  `qb-io-test-system-tls-close-notify`, each case stating what each major does.

- **A TLS read that must write first no longer waits for readability: a renegotiation, a certificate asked for after
  the handshake or a server's handshake flight the socket could not take at once no longer stalls the connection (Huly
  QB-1270).** `SSL_read()` writes when a handshake message answers what it read -- a TLS 1.2 client's ClientHello
  answering its server's HelloRequest, a server's answer to a renegotiation its context allows the client
  (`SSL_OP_ALLOW_CLIENT_RENEGOTIATION`), a TLS 1.3 client's Certificate and Finished answering a CertificateRequest
  sent after the handshake (`SSL_set_post_handshake_auth()`) -- and a server's first reads write its handshake flight.
  When the socket could not take that write, `ssl::socket::read()` answered `0`, "nothing yet", and every io object
  waited for readability: the peer, waiting for that message, sent nothing more, and the connection stalled until a
  timeout ended it. An `ENOBUFS` that write met was taken for a reset and ended the connection, as one a handshake
  step met did (a server's flight, a client's ClientHello), and an `EINTR` a BIO failed it with was made again on
  readability alone, the same stall. `read()` now answers `-1` with a would-block and `read_wants_write()` (under
  Added) is true; a handshake step that meets such an error is kept -- `handshake_status()` answers `0` and
  `handshake_wants_write()` true -- and made again when the socket can take a write; a blocking `connect()`, which has
  no later pass to make it again, still fails on it: it returns -1 with the error of the call that failed (`ENOBUFS`,
  an `EINTR`) as the thread's last error, never the would-block the io layer is told. Where OpenSSL ended the session
  on the error (OpenSSL 4) the read reports it aborted (the entry above). The io objects that read -- `io<>`,
  `input<>`, the server sessions -- watch writability alone for that read, and read again when it comes: OpenSSL reads
  nothing before that write leaves. The other direction had the mirror defect: `SSL_write()` takes nothing while such
  a handshake waits for the peer's next message, and `write()` answered `0` with writability still watched on a socket
  that stays writable, so the loop dispatched the object on every pass until the peer answered. `write_wants_read()`
  (under Added) is true after such a `0`; the io objects -- `output<>` included -- then watch readability alone, and
  the pass that follows the peer's message writes again. An empty write arm made before or during the wait
  (`ready_to_write()`, `publish()` with no operand) still earns its `eos`. Not such a write: a TLS 1.3 KeyUpdate the
  peer requests is answered by this side's next write, never by its read (OpenSSL's choice, measured with OpenSSL 3.5,
  3.6 and 4.1). Plain TCP pays nothing on its read and write passes, and a TLS read of data nothing either; a TLS
  write pass with output queued asks OpenSSL whether a handshake is under way (`SSL_in_init()`): +55 instructions a
  TLS echo round trip (+0.20 %), +245 a 64 KiB bulk round (+0.03 %) (callgrind, g++ 14 -O3). Witnessed in
  `qb-io-test-system-tls-read-wants-write` through `io<>`, `input<>`, a server session and `output<>`, on Linux
  (OpenSSL 3.5.7), Windows (3.6.3) and macOS (3.5.9 and 4.1.0), and, for the blocking connect, by
  `ABlockingConnectWhoseHandshakeMeetsAKeptErrorTellsThatError` in `qb-io-test-system-tls-close-notify`.

- **A TLS client that answers data its server sent behind a HelloRequest no longer ends the connection (Huly
  QB-1270).** A TLS 1.2 server may send application data after its HelloRequest, before it reads the client's
  ClientHello, and OpenSSL takes such data during the renegotiation from `SSL_read()` alone. An io object that answered
  the first such record queued its answer, and its write pass called `SSL_write()` during the renegotiation, which
  drives the handshake too: with a second record behind the first, the connection ended -- no error reported to the
  object (reason 0, system error 0), its answer never delivered (measured with OpenSSL 3.5.7 on Linux, 3.6.3 on
  Windows, 3.5.9 and 4.1.0 on macOS). `io<>` and the server sessions now let their read drive a handshake under way
  after the first (`ssl::socket::rehandshaking()`, under Added) and write what they queued once it completes -- no
  later than OpenSSL's own write would: it writes no application data before the handshake ends. `output<>`, which
  never reads, still drives the handshake with its write, and so does a `close_after_deliver()` drain, whose read pass
  is off: there the connection still ends when the peer's next record is application data. Witnessed by
  `AClientAnswersDataItsServerSentBehindAHelloRequest` in `qb-io-test-system-tls-read-wants-write`.

- **A TLS 1.2 renegotiation its server asks for while the client's socket is full no longer stalls once the socket
  drains (Huly QB-1270).** OpenSSL defers a renegotiation behind a record it holds unwritten -- a HelloRequest read
  while the socket could not take the client's last record -- and starts it at its next read or write with nothing
  left to write. The write that sent that record was the io object's last: it then waited for readability, and the
  server, waiting for the ClientHello, sent nothing more (measured with OpenSSL 3.5.7: the renegotiation still pending
  after 5 s). `io<>` and the server sessions now make a read once a record OpenSSL held -- for a full socket, or after
  a socket error a write is made again after -- has left: it starts the renegotiation, which the read then drives (the
  entry above); a read that finds nothing costs an `SSL_read()` whose `recv()` would block, and a dispatch. Witnessed
  by `ARenegotiationBehindAHalfWrittenRecordCompletes` in `qb-io-test-system-tls-read-wants-write`.

- **An io component that was never started no longer answers, or arms, from the memory its watcher was built in: an
  `output<>` that publishes before `start()` no longer aborts a build that keeps the loop's assertions (Huly
  QB-1270).** libev leaves the descriptor and the event mask of a new watcher indeterminate until its first `set()`,
  and `input<>`, `output<>` and `io<>` read that mask as what they watch -- `is_reading()`, `is_writing()`,
  `ready_to_read()`, `ready_to_write()` -- before their first `start()` too, since `publish()` asks
  `ready_to_write()`. A component's watcher is built in a block the listener recycles per handler type, so a component
  built after one of its kind was destroyed read that one's mask: it answered `is_reading()` or `is_writing()` true
  for a watcher that watched nothing, and its `ready_to_read()` or `ready_to_write()`, finding the event watched
  already, armed nothing. In memory fresh from the allocator the mask was whatever it held: an MSVC debug heap fills a
  block with `0xCD`, and an `output<>` that published before `start()` then started its watcher with a mask the loop
  refuses -- `libev: ev_io_start called with illegal event mask`, an assertion that aborts the process.
  `event::io`'s constructor now sets both: no descriptor, no event. Witnessed in
  `qb-io-test-system-async-bases-framing` by `ANewIoWatcherIsOnNoDescriptorAndWatchesNothingWhateverItsStorageHeld`,
  `ABaseBuiltOverTheWatcherOfOneThatDiedWatchingWatchesNothing` and `OutputStartSendsWhatWasPublishedBeforeIt`.

- **`clear_protocols()` called while a protocol dispatches no longer destroys that protocol under its own
  `onMessage()` (Huly QB-1278).** Called from a protocol's `onMessage()`, from the handler it hands the message to (a
  WebSocket `on(message)` or `on(ping)`, an HTTP/1.1 `on(request)`), or from anything those call, it destroyed every
  protocol the component owned on the spot -- while the read loop was still inside the active one's `onMessage()`.
  The modules' protocols touch their own state after their handler returns: qbm-http's WebSocket decoder resets its
  message and frame after a data frame and writes the Pong after a Ping, its HTTP/1.1 server and client reset their
  message, qbm-redis's protocol walks its pending replies. So a handler that cleared read and wrote freed memory --
  AddressSanitizer: a heap-use-after-free, a write in the WebSocket `Message::reset()` and one in the decoder's
  control-frame path. From the read loop's dispatch, `clear_protocols()` (and `reset_for_reconnect()`, which calls
  it) still detaches every protocol at once -- `protocol()` is the `NoProtocol` sentinel when it returns, nothing more
  is read for them, a protocol switched in afterwards is the active one -- but destroys them once the read pass has
  returned: for `async::io` and `async::input` right after the message loop, before the output flush, `dispose()` and
  `on(event::disconnected&&)`; for `buffered_io` (QUIC streams) at the end of `process_input()`, before its
  `pending_read` / `eof` hooks. So a cleared protocol's destructor runs after the rest of the handler that cleared it
  and of its own `onMessage()` (a WebSocket Ping whose handler cleared still gets its Pong), after the constructor of
  a protocol switched in after the clear, and after that protocol has parsed what the same read already buffered; its
  memory is held until the pass ends. It runs with the component's dispatch flag set, so its `disconnect_now()` defers
  as from a handler. Outside the read loop's dispatch the protocols are destroyed before the call returns, as before,
  unless the component holds a `protocol_pass()` across the call (under Added). `switch_protocol()` still destroys
  nothing. Every clear, at once or deferred, ends its protocols one at a time, front to back (the order they were
  switched in; with libc++, 3.3.0 destroyed them back to front), each out of the list before its destructor runs,
  the sentinel already active: a destructor's `switch_protocol()` installs a protocol that is kept, and its
  `clear_protocols()` joins the clear under way. The component's own end is the last of those clears, for `async::io`,
  `async::input`, `buffered_io` and `async::file_watcher`: until 3.4 a protocol's destructor it ran that called
  `clear_protocols()` destroyed the same protocol again, without end, and one that called `switch_protocol()` wrote
  into a list already freed; what it switches in now ends with the component. `reset_for_reconnect()` stays forbidden
  from a handler, for its buffers: the dispatch frees the message's bytes from the `in()` it empties. The cost is one
  load and one branch per read pass, nothing per message, and no octet per component
  (`qb::io::async::detail::protocol_list`, the 24 octets of the vector it replaces); an A/B on an M4 (macOS arm64)
  resolves no slowdown on the `buffered_io` and TCP read loops, an HTTP/1.1 request through the server or the
  WebSocket decoder. Witnessed in `qb-io-test-system-async-bases-framing` (`io`) and
  `qb-io-test-unit-buffered-io-session` (`input`, `buffered_io` and `ProtocolList.*`): a handler that clears,
  disconnects then clears, or clears then switches.

- **A connection a standalone qb-io object ended itself no longer leaves a peer that keeps writing blocked for ever,
  and the object's last bytes are no longer reset away when it is destroyed or connects again (Huly QB-1270).** In
  3.3.0 a standalone object -- every client: no server owns it -- that ended its own connection (`disconnect()`, a
  framing error, a size guard, the end of `close_after_deliver()`) shut its sending side down and kept the half-closed
  descriptor until it was destroyed or its next connection replaced it. Nothing read that socket any more. A peer that
  went on writing filled the two socket buffers -- 2 721 280 octets over a Linux loopback, 327 680 on Windows -- and
  then blocked, with no error, for as long as the object lived; and the close that came at last, with the peer's bytes
  unread, was a reset, which on Windows destroys what the peer has received and not read yet: the object's own last
  bytes, an HTTP/2 GOAWAY, lost at its destruction or its reconnection. Every client built on `async::tcp::client` had
  it (qbm-http's HTTP/1.1, HTTP/2 and WebSocket clients, qbm-redis, qbm-pgsql). `dispose()` now gives the descriptor
  to the thread's loop (`detail::end_transport`, `detail::close_after_peer`, `qb/io/async/lingering_close.h`), which
  shuts the sending side down -- the peer reads everything queued, then EOF --, reads and drops what the peer still
  sends, and closes on the first of the peer's EOF, a socket error, `linger()` or 16 MiB dropped (a `linger()` of
  zero, or a size guard -- `message_too_large`, `buffer_overflow` --, closes at once); the object holds nothing of the
  connection and is destroyed or reconnected at once. What is readable is read in the call, so a peer that had
  already closed costs no watcher and no allocation; a node that cannot be allocated closes at once and leaves nothing
  registered; a closing socket is read once more before its final close, so that octets still in this side's send
  queue are delivered -- all but where the 16 MiB budget ends it, which resets the peer. Witnessed by
  `qb-io-test-system-close-after-peer` and its `-loop`, `-tls`, `-alloc` and `-posix` (POSIX only) companions, run
  under the epoll, io_uring, poll and select backends, and all but `-posix` with MSVC on Windows.

- **A server session that ends its own connection with nothing left to write no longer resets a peer that was still
  sending (Huly QB-1270).** A session `disconnect()`ed with everything it had queued written was released by its
  server at once and its destructor closed the socket with the peer's bytes unread: a reset, and on Windows the peer
  never read the session's last bytes (qbm-http's HTTP/2 server sends its error GOAWAY so: a Windows client that was
  still sending read none). The session is still released at once; its descriptor now goes to the loop, as a
  standalone object's does, when nothing is left to write, the session did not already linger, no size guard ended it
  and its `linger()` is positive. Witnessed by `qb-io-test-system-session-close-after-peer`.

- **A disposed server session that something still holds is no longer dispatched on every loop pass (Huly QB-1270).**
  `server.session(id)` is a `shared_ptr`: a session kept after its dispose had a started watcher on a descriptor that
  stayed readable, and the loop called the dead session on every pass until it was let go (200 dispatches in 200 idle
  passes). `io<>`, `input<>` and `output<>` stop a session's watcher in `dispose()`, whoever ended the connection.

- **`ssl::socket::release_handle()` detaches the TLS socket's `SSL` object from the descriptor it gives away (Huly
  QB-1270).** The `release_handle()` a TLS socket inherited from `tcp::socket` left a healthy `SSL` object bound to a
  number the socket no longer owned: once that number was closed and handed out again, a `write()` on the socket
  wrote a TLS record of the ended connection into the unrelated connection that now had the number (measured on Linux
  and Windows: 27 octets). `qb::io::tcp::ssl::socket::release_handle()` (under Added) frees the socket BIO -- the
  descriptor stays open -- and clears the connected state before the inherited release, so a `read()` or a `write()`
  afterwards fails; the io objects call it when the loop takes the descriptor of a connection they ended. Witnessed by
  `qb-io-test-system-close-after-peer-tls`.

- **An io object that disconnects after its thread's loop is gone no longer writes into the freed loop, and the
  connection it ends is closed in the call (Huly QB-1246, QB-1270).** `disconnect()` asks for its teardown by feeding
  an event to the object's watcher; fed after the thread's `listener::current` was destroyed, the event was queued on
  the loop that listener had freed -- a write into freed memory, silent in a release build. The destructor of a
  module's client calls `disconnect()` (qbm-http's HTTP/1.1 and HTTP/2 clients, qbm-redis's node pool), so a client
  with static storage did it at every process exit. The event is now dropped there (`detail::feed_own_watcher`,
  `listener.h`); `disconnect_now()` still completes the teardown in the call, and the connection it ends is closed in
  the call -- the FIN, what is readable read, the descriptor closed -- instead of being handed to the loop. Starting
  or restarting a watcher after the loop stays outside the contract (the note on `event::base`). A connection a
  coroutine frame ends while its thread's listener is destroyed is closed by that teardown. Witnessed by
  `qb-io-test-system-close-after-peer-teardown`.

- **A loop that has held an `ev_periodic` no longer polls and runs on every non-blocking pass under
  `QB_EV_USE_TIMERFD=ON`, and a periodic sees a step of the wall clock under non-blocking passes in every build (Huly
  QB-1277).** The first `ev_periodic` a loop starts -- one a program starts on its listener's loop
  (`listener::loop()`) -- creates the loop's realtime timerfd, the descriptor that turns readable when the wall clock
  is set, and it lives as long as the loop. The loop counted it in `ev_io_count`, which the gate of a non-blocking
  `listener::run()` reads to decide on a poll, so from that periodic on, stopped or not, every `run(EVRUN_NOWAIT)`
  polled the backend and ran `ev_run`, in a program built with the option, while every timer still fired on time.
  qev now keeps that timerfd out of the count, as it keeps its wake pipe and io_uring's deadline timerfd. Under a
  driver that never blocks, the loop learns of a step of the wall clock by reading that clock again half a second
  after its last read, on a pass, and the gate ran the loop only for the periodic's own deadline: a periodic due in an
  hour, the clock set a day ahead, fired an hour later rather than at once in a build without the option (with it,
  the poll this entry removes saw the timerfd). `ev_timer_next` now names that read while a periodic is active, and
  the gate runs the loop for it as for any deadline: once per half second, with no poll, in every build. A
  non-blocking pass beside a far periodic costs 120 instructions with the option on, where it cost 408.5 and a backend
  syscall, and 120 with it off, where it cost 117 (callgrind, g++ 14 Release, WSL2). Witnessed in
  `qb-io-test-unit-listener-timer-gate` by `ListenerTimerGate.ThePeriodicsTimerfdIsNotAnFdTheGatePolls`,
  `ListenerTimerGate.APeriodicLetsTheLoopReadTheWallClockEveryHalfSecond` and
  `ListenerTimerGate.AFarPeriodicCostsNoLoopPass`.

- **On Linux a loop that has run a path watcher no longer polls and runs on every non-blocking pass once the last one
  stopped, and the Linux aio backend no longer makes every non-blocking pass poll (Huly QB-1277).** The first
  `ev_stat` of a loop -- every `file_watcher`, `directory_watcher` and `use<T>::file` -- creates the loop's inotify
  descriptor, which lives as long as the loop, and its watcher counted in `ev_io_count` from then on: once a core had
  watched a path and stopped, every `run(EVRUN_NOWAIT)` holding anything else -- a far timer, a pending `sleep` --
  polled the backend and ran `ev_run`, in the default build (inotify is compiled in wherever the system has it). qev
  now stops that watcher with the last watch and starts it again with the next; it still counts while a path is
  watched, a change of a file on a local filesystem reaching the loop through that descriptor alone. The Linux aio
  backend (`QB_EV_USE_LINUXAIO=ON`, opt-in, then `QB_EV_BACKEND=linuxaio`) watched its own epoll set through an
  `ev_io` that counted the same way from the loop's creation on; it is the loop's own now, as io_uring's deadline
  timerfd is. A non-blocking pass beside a far timer, after a path watcher started and stopped, costs 113
  instructions where it cost 407.7 and an `epoll_wait` (callgrind, g++ 14 Release, WSL2). Witnessed by
  `ListenerTimerGate.AStoppedPathWatcherLeavesNoFdTheGatePolls` (`qb-io-test-unit-listener-timer-gate`), and by the
  whole binary under `QB_EV_BACKEND=linuxaio` with the backend compiled in.

- **`CircuitBreaker::allow()` counts a reading older than the one its cooldown runs from as no time elapsed (Huly
  QB-1237).** `allow(now_ns)` tested the cooldown as `now_ns - opened_at >= cooldown` on unsigned nanoseconds. A
  reading older than the one the cooldown runs from -- one clock, read in another order: a reading kept from before a
  guarded call whose timeout then opened the breaker, or from before a failed trial -- wrapped to ~1.8e19 ns, and the
  breaker admitted a half-open trial at once, in the middle of its cooldown. The elapsed time now saturates at zero
  (`(std::max) (now_ns, opened_at)` less `opened_at`): such a reading is no time elapsed, the breaker stays open, and
  its trial comes a cooldown after the reading the cooldown runs from, whatever stamped it (the failure that opened
  it, a trial's admission, a failed trial, a failure recorded while open, the release of an abandoned trial). A zero
  cooldown still admits at once, whatever the reading. `ask_guarded` never hands a breaker an older reading -- it
  reads the monotonic clock at the call (under Changed, the `ask_guarded` entry of QB-1199) -- but code that drives a
  breaker by hand could; such code passes the same clock, `qb::mono_now()`'s nanoseconds (the next entry says what a
  time-of-day stamp now does to a breaker). With Apple clang on arm64 the closed and half-open paths of `allow()`
  compile to the same instructions; the open path's `sub` becomes `subs` + `csel`, branchless. Witnessed by
  `CircuitBreaker.AReadingOlderThanTheCooldownsStartCountsAsNoTimeElapsed` and
  `CircuitBreaker.AnOlderReadingIsZeroElapsedAtEveryEdge` (`qb-core-test-unit-circuit-breaker`).

- **A `CircuitBreaker` stamp older than the cooldown's start keeps the breaker's clock, and a trial's admission is
  the start a verdict re-arms from (Huly QB-1264).** `on_failure()` -- an opening, a failure recorded while open, a
  failed trial -- and both forms of `on_abandoned()` stamped the cooldown's start with the reading they were given.
  One older than the current start -- the same clock read in another order -- moved the start back and ended the
  cooldown early: a breaker opened at 1000 s with a 10 s cooldown, then handed the late failure of a call admitted
  while closed, stamped 990 s, admitted its trial at 1000 s. Each of the three writes now keeps the later of the two,
  `(std::max) (opened_at, now_ns)`: a stale stamp leaves the cooldown running from its start, a newer one re-arms it
  as before. And `allow()` records a trial's admission as the cooldown's start: a verdict or a release stamped before
  the admission re-arms the cooldown from the admission, where 3.3.0 re-armed it from the stamp -- opened at 1000 s, a
  trial admitted at 1010 s and given back stamped 995 s, the next trial came at once; it comes at 1020 s now. **The
  start never moves back for the breaker's whole life, `on_success()` included: a reading ahead of the clock -- a
  time-of-day reading passed by hand to a verdict, a release or an `allow()` that admits a trial, a sentinel -- holds
  every later opening until the clock reaches it.** A breaker driven by hand on the time of day (`ctx.time()`) and
  also asked through `ask_guarded`, which passes monotonic readings, therefore refuses every guarded call once a
  time-of-day stamp started its cooldown, for good: drive a breaker on `qb::mono_now()`'s nanoseconds only, and
  replace one that took a date. `ask_guarded` itself changes nothing: its stamps are never older than the cooldown's
  start. With Apple clang each verdict write gains a branchless max (`csel` on arm64, `cmova` on x86-64) and the
  admission a store; the closed path of `allow()`, and `on_success()`, compile to the same instructions. Witnessed in
  `qb-core-test-unit-circuit-breaker` by `CircuitBreaker.AFailureStampedBeforeTheCooldownsStartKeepsIt`,
  `CircuitBreaker.ATrialGivenBackWithAnOlderStampKeepsTheCooldownsStart`,
  `CircuitBreaker.AVerdictStampedBeforeItsTrialsAdmissionReArmsFromTheAdmission` and
  `CircuitBreaker.AnAdmittingReadingAheadOfTheClockHoldsTheStart`.

- **A core given a latency of `qb::duration::max()` no longer polls, and no park of a core lasts more than a second
  (Huly QB-1227).** libc++'s `std::condition_variable::wait_for` of `nanoseconds::max()` returns at once (its end
  overflows into the past; measured, while a span of 200 years waits), so a core given
  `setLatency(qb::duration::max())` returned from every park at once and polled -- 28 million passes a second on an
  M4 --; and a core given a latency over a second held a `qb::Main::stop()` for the whole of it (19.7 s at a 20 s
  latency, measured), as `stop()` only advances counters, to stay safe in a signal handler, and wakes no parked core.
  One park now lasts a second at most (`qb::detail::kLongestPark`), on the condition variable and in the io loop
  alike: a stop lands within a second whatever the latency, and a latency of a second or less parks as before. libev
  already bounded the loop park at 0.743 s, except where it watches for time jumps with a timerfd (Linux,
  `QB_EV_USE_TIMERFD`): there it blocked up to the latency. A park costs what it did (qb-vs-others' `parked-cadence`
  probe on the M4: a mean park of 130.2 against 130.0 us on the condition variable at 100 us, 1201.6 against
  1201.1 us in the loop at 1 ms). Witnessed by `MailboxParkHandshake.AParkLastsASecondAtMostWhateverTheLatency` and
  `MailboxParkHandshake.ALoopParkLastsASecondAtMostWhateverTheLatency` (`qb-core-test-unit-mailbox-park-handshake`),
  `CoreParkPolicy.ACoreGivenTheLongestLatencyParksASecondAtATime`,
  `CoreParkPolicy.ACoreParkedOnItsMailboxSeesAStopWithinASecondWhateverItsLatency` and
  `CoreParkPolicy.ACoreParkedInItsLoopSeesAStopWithinASecondWhateverItsLatency`
  (`qb-core-test-system-core-park-policy`).

- **`qb::io::log::init()` can replace the logger while other threads log (Huly QB-1207).** `nanolog::initialize()`
  destroyed the logger it replaced -- its writer thread, its queue and the queue's buffers -- and only then published
  the new one. A thread that had read the old logger and was still inside its log statement pushed into the freed
  queue (AddressSanitizer: a heap-use-after-free in the queue's `push()`); two threads calling `init` at once reset
  one `std::unique_ptr` from both; and because the old logger stayed published while it drained, every thread kept
  pushing into it, so `init` did not return while a thread logged faster than the writer wrote -- one call took
  2.2 s, returning only when its producer stopped. `initialize()` now runs under a lock, publishes the new logger first,
  and then stops the old one: it drains what it already holds -- every record up to the first one a thread is still
  writing -- and closes its file before `init` returns, as before. A replaced logger is never freed -- a thread can be
  preempted inside a log statement for as long as it likes, and the path every log call takes pays nothing to say so
  -- but kept with its queue (a guaranteed logger's 8 MiB buffer, touched where it was written, and its 128 KiB of
  write flags) and taken back by a later `initialize()` for the same queue, the one stopped longest ago first: a
  process holds at most two loggers per queue it asked for (the default logger and one `init` hold exactly two). The
  records a replaced logger still held when it stopped -- the late one and those after it -- are written by that later
  call, into its file, and lost if none comes. `nanolog::log_file_opened()` answers, on a thread that called
  `initialize()`, for that thread's last call, so two `init` calls racing each other no longer report each other's
  open. At exit the published logger is stopped and drained instead of destroyed -- unless another thread holds
  nanolog's lock then, inside `init` or `log_file_opened()`, which leaves it running; with qb-io's statics in a Windows
  DLL (qb-io built as one, or linked into one) nothing is drained, its writer thread gone by then, as before -- so a
  static destructor that logs after it no longer writes into a destroyed logger: its line is dropped. A thread
  that keeps logging faster than the writer still holds `exit` in that drain, as before. Two writer threads can now
  format at once -- the replaced logger's last drain beside the new one -- so the timestamp is broken down by
  `qb::safe_gmtime()` instead of `std::gmtime()`, whose result is one static object on glibc. The log call itself --
  `NanoLog::operator==`, `NanoLogger::add()`, the queues' `push()` -- compiles to the same instructions. Witnessed in
  `qb-io-test-unit-guaranteed-logger-buffer`: a thread held inside the replaced logger, replacements from two threads
  under a producer (every line written exactly once), the logger stopped longest ago taken back first, and a process
  exit after which a static destructor logs.

- **A child of `fork()` no longer joins, at its `exit()` or in its `qb::io::log::init()`, a writer thread only its
  parent has, and keeps nothing of that thread LeakSanitizer could report (Huly QB-1246).** `fork()` copies the
  calling thread only: the logger a child inherits is published with a writer thread that runs in the parent. At the
  child's `exit()` -- and in a child's `qb::io::log::init()`, which stops the logger it replaces -- nanolog stopped
  that logger as the parent does, by joining its writer. A join of a thread the process does not have is undefined:
  libc++ on macOS refuses it, and the child died of `std::terminate` (`thread::join failed: No such process`, signal
  6); other C libraries return from it or wait. Where it returned, LeakSanitizer found what the parent's writer held
  alone -- the state `std::thread` allocates for it (32 bytes with libstdc++) in a child that calls `init()`, the heap
  buffer of the last record it wrote in any child forked after a long line -- and the child exited 1. A
  `pthread_atfork` handler now counts, in each child, one more fork generation -- it only increments an integer and
  takes no lock -- and a logger records the generation its writer thread started in. Stopping a logger of an older
  generation forgets that thread instead of joining it and leaves the queue and the file writer as copied, so the
  child neither drains its parent's records nor flushes its parent's buffered bytes into the file they share;
  `initialize()` never takes such a logger back, and `log_file_opened()` answers false for it -- a call the child's
  thread made in the parent does not count. The writer thread owns no memory, so a child that forgets it leaves
  nothing unreachable: on POSIX nanolog starts it with `pthread_create`, the logger itself as its argument, and the
  record it writes is a member of the logger (Windows, which has no `fork()`, keeps `std::thread`). Its start and
  join throw `std::system_error` on failure as `std::thread` did, a start over a writer never joined and an exception
  out of the writer still end the program, and a stopped logger keeps no record's buffer. A child that calls `init()`
  gets a logger of its own, drained at its exit -- and should, before it logs: a line logged into the inherited logger
  is never written, stays in memory, and can block for ever when the fork caught the parent's writer, or another of
  its logging threads, inside the queue's lock; `init()` and `log_file_opened()` wait for ever when the fork caught
  another of the parent's threads inside `init` or `log_file_opened()`. A child of `vfork()` must `_exit()`, as POSIX
  says. The parent is unchanged: `init()` still drains the old writer before it returns. Stopping a logger and
  choosing one to take back read the generation, a relaxed load; the log call itself is untouched. Witnessed in
  `qb-io-test-unit-guaranteed-logger-buffer` by a death test whose child destroys a logger built directly, logs and
  exits, and in `qb-io-test-system-logger-fork-exit` -- a child that exits, one that logs and then exits, and one that
  calls `init()` three times, forked right after a line longer than a record's own buffer -- with the parent's file
  holding each of its lines once and none of the child's, and nothing reported in any child under LeakSanitizer
  (clang 19, g++ 14).

- **`qb-core-test-system-actor-arena-poison` passes under clang 19's sanitizers, and still fails when the arena does
  not poison a reaped actor (Huly QB-1246).** The test read the reaped actor through the dangling pointer by a member
  call, `g_doomed->payload()`. Under UBSan's `vptr` check a member call or a member access on a polymorphic class
  first reads the object's vptr outside AddressSanitizer, finds one that names no `Doomed` any more (the destructors
  reset it, the arena's free-list link overwrites it) and reports it, and `-fno-sanitize-recover` ended the process
  on that report instead of the use-after-poison the test expects. clang 19's `-fsanitize=undefined` includes `vptr`,
  so qb's `sanitize` preset was red with clang 19; with g++ 14 it was green. The read now goes through a pointer to
  the data member, `g_doomed->*Doomed::payload_member()`: the same dangling actor pointer and the same load, with no
  dynamic-type check, so only the poisoning can report it: the test passes with clang 19 and g++ 14, and fails ("failed
  to die") when `thread_arena::deallocate` does not poison the block, which the member call could not show -- without
  the poisoning it still died, of UBSan's invalid-vptr report.

- **A task driven by hand and kept across `reset_coro_scheduler()` is destroyed once, by its task (Huly QB-1220).**
  `destroy_all_suspended()` -- which `listener::reset_coro_scheduler()`, `recycle_coro_scheduler()` and so every
  `VirtualCore` teardown run -- destroyed every frame registered as suspended, the spawned ones and the ones a `task`
  resumed by hand owns alike. A hand-driven `task` parked on a `sleep()`, a socket wait or a channel's `recv_for()` /
  `send_for()` and kept across the reset then destroyed its frame a second time when it went; and the awaiter in it,
  which cached the scheduler it registered with, reached that destroyed scheduler at its destruction and at its
  watcher's firing (AddressSanitizer: a heap-use-after-free in `CoroutineScheduler::forget()`, from
  `~timer_awaiter`, `~timed_recv_awaiter` and `~timed_send_awaiter`). The scheduler now destroys only what it owns --
  a spawned root and its chain -- and drops a frame it does not own from its bookkeeping, unreported, for its task to
  destroy. Each thread keeps a table of the schedulers alive on it, 16 at most; an awaiter and a channel's timed wait
  reach the scheduler they registered with while it lives, current or not, and the current one otherwise -- the
  cached pointer is compared, never followed once its scheduler is gone --, and an awaiter whose watcher fires with no
  scheduler current binds the loop's (`schedule_via_current()`) instead of the one it cached. So a wait still parked
  on its watcher when the reset runs wakes later, in the next scheduler, and so does a socket wait whose watcher had
  already fired; a wait whose wake had already queued the frame in the scheduler the reset destroyed or recycled -- a
  timer, a channel's watchdog or hand-off, a mutex or semaphore grant, an async completion -- is not resumed.
  `reset_coro_scheduler()` unbinds the thread's current scheduler only when it is its own -- a temporary listener
  that never created one left the thread with none --, a scheduler destroyed while it is the current one unbinds
  itself, where it left the thread's current pointer dangling, and an `Actor` re-resolves its cached scheduler
  whenever none is bound, through `CoroutineScheduler::current()`, which binds the loop's; its debug cross-thread
  guard checks that the calling thread runs the actor's `VirtualCore`. Beyond 16 schedulers on a thread, an awaiter
  falls back on the current one, and a frame registered with one of the rest that is not current stays in its sets; a
  scheduler must die on the thread that built it. A handle `detach()`ed from its task and dropped is leaked by
  whoever dropped it, as with no reset. A parked timed wait costs 50 to 58 instructions more a message on g++ 14
  (callgrind, `qb-io-bench-channel-timed`), +0.5 to +1.9 % in time on an i9-12900K, level on MSVC 19.51; a
  try-send, a try-receive and an untimed parked hand-off execute the same instructions as before. Witnessed in
  `qb-io-test-unit-scheduler-lifecycle` for `sleep()`, `recv_for()`, `send_for()`, a socket wait and
  `recycle_coro_scheduler()` -- each destroyed once by its task, each woken in the next scheduler or with none bound
  --, in `qb-io-test-unit-scheduler-abandoned-frames` for the teardown, and in `qb-core-test-system-coroutine-basics`
  for an actor that spawns after a reset on its core.

- **A `task` destroyed unfinished leaves the queue of every scheduler of its thread, not only the current one's (Huly
  QB-1245).** `~task`, and a move-assignment over an unfinished task, scrubbed the frame from the current scheduler
  before freeing it. A waker queues a frame in whichever scheduler is current when it fires: a channel's or a mutex's
  hand-off, an event's `set()`, a timer whose watcher fired under another scheduler. So a task destroyed while another
  scheduler was current, or none, left the entry in a live scheduler, whose next `run_ready()` or teardown drain read
  the freed frame (`done()`, then a resume; the coroutine frame pool hides it from AddressSanitizer).
  `forget_frame_if_current()` now scrubs the current scheduler, every other live one of the thread (the table of 16,
  the entry above) and one destroying its frames beyond that table; with one scheduler per thread -- a
  `VirtualCore`'s -- it costs one more thread-local read, on the path of a frame destroyed unfinished only
  (`when_any`'s losers, cancellations). A spawned root its scheduler destroys -- `destroy_all_suspended()`,
  `cancel_spawned()`, the reclaim of every helper -- never goes through `~task`, and only its own scheduler's queues
  were scrubbed: it is now scrubbed from every other scheduler of the thread that may hold it, as `~task` does, in one
  pass over the table -- three thread-local reads per reclaimed frame, and with one scheduler per thread nothing more.
  Both scrubs run out of line (`QB_NOINLINE`): their table walk sits on cold paths, and inlined into every `~task`
  and into `run_ready()` it slowed paths that never run it. Witnessed in `qb-io-test-unit-scheduler-lifecycle`: a
  channel wake queued under one scheduler and its task destroyed under another or with none current, a timer armed
  under one scheduler and fired under another, a thread's 17th scheduler destroying its frames while another is
  current, and a spawned root woken under another live scheduler, then destroyed and cancelled by its own.

- **A coroutine that awaits a `task` it does not own leaves it no continuation once destroyed (Huly QB-1243).**
  `co_await t` on a task held elsewhere -- a member, a slot of a shared state, a variable of an outer scope -- set that
  task's continuation to the awaiting frame, and nothing took it back: a spawned coroutine destroyed by its scheduler
  while it waited -- `reset_coro_scheduler()`, `recycle_coro_scheduler()`, a `VirtualCore`'s end -- left the task
  naming the freed frame, which the task's completion resumed. An lvalue await now goes through
  `task::operator co_await() &`, which returns a borrow, `detail::borrowed_task_awaiter`, a temporary of the
  `co_await` expression, so it lives in the awaiting frame: while it waits, the two frames are linked, the awaiting
  frame destroyed first clears the task's continuation -- the task then finishes into nothing, for its owner to
  destroy -- and the task's frame destroyed first cuts the link in its promise's destructor. A temporary or
  `std::move(t)` goes through `operator co_await() &&`, which returns the task itself: awaited as before, no borrow --
  `t` is not moved out of its holder, so a task held elsewhere is awaited as an lvalue. An lvalue await stores two
  pointers at its suspension and clears two at the end of the full-expression holding the `co_await`, and the
  awaiting frame holds one pointer more for it; every task frame carries one pointer more and tests it at its
  destruction. A `coroutine_scope` child's wrapper awaits the task its own frame holds as
  `co_await std::move(inner)`, and borrows nothing. Witnessed in `qb-io-test-unit-scheduler-lifecycle`: a spawned
  coroutine awaiting a task parked on a channel, destroyed by its scheduler, and one awaiting a task parked on a timer
  across the listener's recycle; and a task destroyed while a coroutine awaits it, and a task outliving the coroutine
  it completed for.

- **A spawned root that finishes under another live scheduler is freed once, and its owner keeps no handle to it
  (Huly QB-1243).** A root completes where it was resumed -- by a waker that queued it in the scheduler current when
  it fired, or by hand, as an `ask` reply resumes a frame inline -- and its destruction was deferred to the scheduler
  current at its final suspension. That scheduler freed it and erased it from its own ownership set, not the owner's:
  the owner's next `destroy_all_suspended()` (a reset, a recycle) read `done()` of the freed frame, and destroyed the
  coroutine the frame pool had since placed in that block; and the owner's `cancel_spawned()` of a finished root
  still waiting in the other scheduler's deferred destructions freed it, then that scheduler's drain freed it again.
  A drain that frees a root it does not own now erases it from its owner's set, and a reclaim nulls it in the other
  schedulers' deferred destructions -- both through `CoroutineScheduler::scrub_elsewhere()`, which reaches every live
  scheduler of the table and the current and destroying ones beyond it (an owner beyond the table that is neither is
  not reached). A drain pays for it only on that foreign path; a reclaim pays it each time, and with a second
  scheduler on the thread that is one set erase and a walk of that scheduler's deferred list. The teardown drain pops
  its deferred destructions one at a time, as `run_ready()` does: it walked them with a range-for, and a destruction
  that cancelled another root of the list -- a frame whose parameter or local reclaims one, as a helper's teardown
  does -- erased it under the loop, which read past the list's new end and destroyed that root a second time.
  Witnessed in `qb-io-test-unit-scheduler-lifecycle`: a root finished under another scheduler, then its owner's
  reset; the same freed by the other scheduler's teardown; a finished root waiting in the other scheduler's list,
  cancelled by its owner; and a teardown drain whose destruction of one finished root cancels another of its list.

- **A task kept across a reset while it awaits a helper that spawns frames leaves that helper no handle to a frame the
  reset destroyed (Huly QB-1238).** `when_all` and `when_any` (their branches), a timeout (its runner),
  `make_cancellable()` (its runner), `cancellable_sleep()` and `with_deadline()` (their timers) and a scope's timed
  join (its timer) spawn frames the scheduler owns and keep each one's handle in their shared state, to reclaim it
  with `cancel_spawned()` if the awaiting coroutine goes first. A task driven by hand, kept across
  `reset_coro_scheduler()` or `recycle_coro_scheduler()` while it awaited one of them, lost those frames to the reset
  with their handles still recorded, and when its owner destroyed it the helper's teardown reclaimed whatever frame
  the frame pool had placed at those addresses since -- a frame of an unrelated coroutine of the next scheduler,
  which then never finished. Each of those frames now holds its helper's state as its parameter,
  `detail::spawned_state`, whose destruction clears the slot: whether the frame ran, parked or never started;
  `cancellable_sleep()` spawns none any more, its timer is in its own frame. The
  detached workers of `make_pipeline()`, `async_stream::backpressure()` and `debounce()` had the same defect through
  their lease (`detail::worker_lease`): a worker the reset destroyed before it ever ran left its slot behind; their
  `slot_guard` is now the worker's parameter. The inner tasks those frames awaited keep no continuation to them
  either (Huly QB-1243, above). The frames the reset destroyed never resume such a task -- a timeout's own timer still
  fires and a cancelled token still resumes it; a `make_shared_task()` and a scope's untimed join keep no handle --
  and its owner destroys it safely. Witnessed in `qb-io-test-unit-scheduler-lifecycle` for each of the eleven helper
  frames: a second task of the same shape, started after the reset in the blocks it freed, finishes.

- **A connect driven by hand and kept across a reset resumes through the scheduler current at its completion, not the
  one the reset freed (Huly QB-1234).** In 3.3.0 the awaiters of `tcp::connect()`, `tcp::connect_with_socket()` and
  `tcp::starttls_connect()` cached the scheduler current at their suspension and resumed through it when none was
  current at the completion. A task that awaited one of them without being spawned, kept across
  `reset_coro_scheduler()`, saw its connect complete -- the connect's event survives the reset -- with none bound, and
  its awaiter queued it in the freed scheduler: a heap-use-after-free. They now resume through `schedule_via_current()`,
  which binds the loop's scheduler if none is, as every other waker of qb-io does; no scheduler is cached, and the
  suspension still binds the thread's own if none is. Witnessed in `qb-io-test-system-tcp-connector-loopback`
  (`connect()`, `connect_with_socket()`) and `qb-io-test-system-tls-starttls-upgrade` (`starttls_connect()`).

- **`qb/utility/abi.h` compiles without a warning under g++ on macOS: `QB_ABI_RETAIN` is applied on ELF only (Huly
  QB-1271).** In 3.3.0 the macro was `__attribute__((retain))` wherever the compiler knew the attribute. GCC knows it on
  Mach-O too, but honours it only on ELF and warns elsewhere -- "'retain' attribute ignored" on the fingerprint array --
  so every g++ consumer on macOS building with `-Werror` failed to compile anything that includes a qb header; Apple
  clang is silent, and g++ on Linux is ELF. It now also requires `__ELF__`: on ELF `retain` (SHF_GNU_RETAIN) still
  keeps GNU ld's `--gc-sections` from discarding the fingerprint, and on Mach-O `used` already implies no_dead_strip.
  MinGW and Cygwin GCC lose the same warning. Witnessed in `qb-io-test-unit-abi-header-alone`, which pins the macro to
  `retain` on ELF and to nothing elsewhere, and whose only qb include is `abi.h`: under `QB_TESTS_WERROR` a g++ build
  of it off ELF fails on any warning the header raises.

- **A QUIC connection qb closes on a stream queue overrun or an ALPN refusal tells its peer why, with a code from the
  right space (Huly QB-1275).** In 3.3.0 a stream TX queue that overran `max_pending_stream_frames` or
  `max_pending_stream_bytes` closed with an application close carrying `disconnect_reason::buffer_overflow` cast to an
  integer -- past the varint range, so the clamp sent code 0 -- and the client's check of the negotiated ALPN closed
  with an application close too, which a Handshake packet carries as APPLICATION_ERROR 0x0c (RFC 9000 §10.2.3),
  written from inside ngtcp2's `handshake_completed` callback, which ngtcp2 forbids; a server sharing no ALPN with its
  client answered without one (`SSL_TLSEXT_ERR_NOACK`) and left the client to notice. A stream queue overrun now
  closes with a transport INTERNAL_ERROR (0x1); a server sharing no ALPN refuses inside the handshake with the TLS
  alert `no_application_protocol`, CRYPTO_ERROR 0x178, as RFC 9001 §8.1 requires; a client whose server selected none
  closes with the same alert, its check setting it and failing the callback so that the read that returns writes the
  close. A failure of the TLS stack, or of a qb callback, closes with the alert raised, else with INTERNAL_ERROR --
  never the PROTOCOL_VIOLATION ngtcp2 infers. Each side of a refusal reports `handshake_failed`: a received close that
  carries a TLS alert reads so, with the code the peer sent (Huly QB-1284). The datagram path's and the writer's
  failures close on the wire too (Huly QB-1283). Witnessed in `qb-io-test-system-quic-handshake`, by the
  CONNECTION_CLOSE the peer received and the reason each side reported: a stream queue overrun by
  `max_pending_stream_frames = 1` and by `max_pending_stream_bytes = 8`, a server sharing no ALPN, a server that
  selected none, and a shared ALPN negotiated with no close.

- **qb-core measures an async `onInit()`'s activation deadline and a `Supervisor`'s restart window on the monotonic
  clock (Huly QB-1199).** In 3.3.0 the activation deadline read the wall clock (`qb::wall_now()`) and the window
  `Actor::time()`, the core's sample of it, so a step of the time of day -- an NTP step, a `settimeofday`, a manual
  change -- moved them by the step. Forward, an activation failed at once (1 ms into a 1 s deadline after a 30 s step)
  and the window forgot the restarts it held, so a failure past the cap was restarted instead of escalated; back, an
  activation outlived its deadline by the step (31 s for 1 s) and the window held restarts past it, so a failure
  escalated. Both now read `qb::mono_now()` in nanoseconds, like the request deadlines; the park a core takes while an
  actor is Activating, capped by the nearest activation deadline, follows. On Linux they now leave a system suspend
  out, as every loop timer does. `Actor::time()` is unchanged: a date, the wall clock's nanoseconds; the public delays
  that read it are under Changed. Witnessed in `qb-core-test-system-delay-clock`, which steps the time of day inside
  its own process (registered where it can: not on Windows, a shared qb-core on macOS or a statically linked standard
  library).

- **A `ready_async()` that ends while the core ends the activation it waits for leaves nothing behind (Huly QB-1284).**
  The core ends an activation in steps that run the program's code: it destroys what `onInit()` threw, tells the
  dead-letter hook of the events held for the actor and destroys their payloads, cancels the actor's scope, destroys the
  actor, or, the init a success, replays the held events to its handlers; its own teardown destroys payloads too. A
  waiting coroutine destroyed in one of these steps -- a `cancellable()` wait whose scope ends there, a task that an
  object dying there owns -- could not withdraw. In 3.3.0 the core then called through the freed frame and wrote to it:
  a crash, another coroutine resumed by mistake -- a wait begun just after, on another actor, whose frame took the same
  memory, answered with what this one did --, and the waits behind it on that actor told nothing before their timeout. A
  wait now withdraws at any instant, and each one still there is told once: `true` when the actor activated, `false`
  when its activation failed. When a handler throws while the held events are replayed, the wait is told `true` like the
  others, the actor being active; it was told `false`. A core torn down tells nothing, as before. Withdrawing looks
  nothing up any more.
  Witnessed in `qb-core-test-system-init-waiter-lifetime`: one case a step, with each of three waits leaving in turn.
  An AddressSanitizer build runs any test of the suite with every coroutine frame given back to the allocator when
  `QB_TEST_UNPOOLED_FRAMES=1` is in its environment, and always runs that one so.

- **An actor that subscribes to a `qb::PubSub` in its `onInit()` hears what is published, whatever it does next there
  (Huly QB-1284).** In 3.3.0 every `subscribe()`, and every 1 024th publication, dropped the subscribers whose
  `onInit()` had not completed: an actor that subscribed and then awaited lost its subscription to the next subscriber,
  and one added at run time lost it to a child it added there that subscribed too, its `onInit()` awaiting or not. It
  was told nothing and heard nothing. Such a subscriber is now kept, one that subscribes in its constructor as well, and
  `subscriber_count()` counts it. What is published while its `onInit()` runs is delivered, in order, once that
  completes -- up to `VirtualCore::kActivationStashCap` events, past which its activation fails: subscribe once the
  awaits are done, unless what is published meanwhile is wanted. Witnessed in
  `qb-core-test-system-pubsub-subscriber-states`: 28 states of a subscriber, by its id and by a service's address.

- **A published event may call its bus from its constructor (Huly QB-1284).** `qb::PubSub::publish()` builds one event
  for each subscriber. In 3.3.0 one whose constructor subscribed an actor, or unsubscribed one, had the publication go
  on over memory the list had given back, or pass a subscriber over. A publication now reaches the subscribers of when
  it began, each once, and what its events change is there for the next one: subscribe, unsubscribe, publish, kill.
  Witnessed in `qb-core-test-system-pubsub-fanout`.

- **A `ready_async()` or an `ask()` whose coroutine outlives its core leaves nothing behind (Huly QB-1284).** A program
  may hold a coroutine outside every actor, and destroy it between two engines, or under another engine on the same
  thread. In 3.3.0 the deadline of its wait stayed linked to the others of the core that had ended: destroying two such
  coroutines wrote to the memory of the first. The end of a core now takes every deadline out of its order, and fires
  none.

- **`ready_async()` waits for an actor that is still being added (Huly QB-1284).** Asked on an actor from its own
  constructor, or from what its `onInit()` runs before it first awaits, it answered `false` at once in 3.3.0, whatever
  became of the actor. It now answers what the activation comes to, within its timeout.

- **A core that ends with many actors alive ends in time proportional to their number (Huly QB-1284).** In 3.3.0 each
  removal looked for the next actor from the first slot on. The actors are destroyed in the same order.

- **An activation whose stash overflowed fails, even when its `onInit()` returns `true` before the core cancels it
  (Huly QB-1284).** An event that finds the stash of an Activating actor full (`VirtualCore::kActivationStashCap`) is a
  `stash_overflow` dead letter and fails the activation on the next pass, which cancels the `onInit()`. In 3.3.0 an
  `onInit()` that returned `true` in between -- its await done in the pass that followed the overflow -- activated the
  actor: what its stash held was delivered and the event past the bound lost, reported by that dead letter alone. The
  activation now fails however the `onInit()` ends: each event held is an `init_failed` dead letter, its watchers are
  told `init_failed`, a `ready_async()` on it answers false, and the CRIT line `async onInit failed — removing` is
  logged. The WARN line of the cancellation that follows an overflow names its cause,
  `activation stash overflowed — cancelling onInit`; in 3.3.0 it said `activation deadline expired`.

- **A `qb::dedup_map` value dies with the map whole, so its destructor may call `find()` or `put()` (Huly
  QB-1284).** In 3.3.0 `clear()` destroyed the values while the index still named them, an eviction destroyed the
  evicted value before the new entry was in, a replacement released the old value inside the assignment, the
  destructor destroyed the values after the index, and a move assignment destroyed the old values while the old index
  named them: a value whose destructor reached back into its map -- a response holding a handle that tells the
  responder it is gone -- read a list mid-clear, a freed node or a destroyed index. An evicted or a replaced value now
  dies at the end of `put()`, the new value in and the map within its capacity, whether its type moves or only copies.
  `clear()`, the destructor and a move assignment empty the index, then take each entry out of the list before it dies,
  so a dying value meets a consistent map; what it puts goes too, and `clear()` returns an empty map. Nothing allocates that
  did not, and the key and value types need nothing they did not. A `put()` that throws --
  memory refused, a hash, a copy of the key, a move or an assignment of the value -- leaves the key the value it had, or
  none, and a map that works on, within its capacity: in 3.3.0 it could leave an entry the index did not name, whose
  eviction took the entry of a later `put()` of the same key out of the index -- never found again, its effect run a
  second time --, or a value moved from, which `find()` then answered.

- **The async TCP connector delivers a deadline already past when an attempt arms it from the loop, not inside
  `connect()` (Huly QB-1200).** An attempt arms the connect's deadline once its TCP connect is in progress. In 3.3.0 a
  deadline already behind the clock by then -- a name resolution, which `run()` makes synchronously, longer than the
  timeout -- went to `async::callback` with a zero delay, which runs its function inline: the completion callback ran
  inside the caller's `tcp::connect(...)`, re-entering it, as no other failure of the connector does. It now ends the
  connect there: the attempt's watcher is dropped -- a connect completing in the next turn does not win over its
  deadline -- and the failure is delivered once, from the loop, as every other failure is. The coroutine form was not
  affected (its completion schedules the resume). Witnessed in `qb-io-test-system-connector-clock`, through the four
  constructors.

- **`coroutine_scope::join_any()` answers the task that completed first, not the lowest completed index
  (Huly QB-1217).** Its caller is woken through the ready queue, and in 3.3.0 `await_resume()` scanned the tasks in
  index order for one marked completed: a task that finished between that wake and the caller's resume -- a loaded
  loop runs every expired timer in one pass -- was completed too, and a lower index won. A 5 ms worker at index 1 and a
  50 ms one at index 0 answered 0 whenever the loop stalled past both deadlines. Each task now records its rank among
  the scope's completions, and `join_any()` answers the lowest rank; the rank travels with the task through
  `prune_completed()`. A scope whose tasks had already finished before the call answers the first of them to finish,
  as documented. Witnessed by `ScopeStructuredConcurrency.JoinAnyAnswersTheFirstCompletionWhenSeveralPrecedeTheResume`
  (`qb-io-test-unit-scope-structured-concurrency`).

- **A timed wait or a `select()` leaves nothing behind on a channel, and its watchdog dies with it
  (Huly QB-273).** In 3.3.0 a `recv_for()` that timed out, a `send_for()` that timed out, a `select()` another
  channel won and a wait reclaimed while parked all left their entry in the channel's waiter ring until a later send
  met and skipped it: a live, quiet channel accumulated one dead entry per timeout -- each holding a shared state or
  guard alive -- and every `send_for()` scanned that history to decide its fast path. The detached timer coroutine
  that guarded a timed wait lived to its deadline even when the wait was won at once, its `ev_timer` armed: at a 30 s
  timeout and ten thousand waits a second, three hundred thousand frames and timers in flight. The awaiter now owns
  its select state and its watchdog inside its own frame (an `ev_timer` on the thread's loop, stopped when the wait
  ends), retracts its entry when the watchdog fires and in its destructor while the channel lives, and the parked
  senders and select registrations are intrusive lists whose nodes live in the awaiters: no allocation of their own
  on `recv_for`, `send_for` and the variadic `select` (the vector `select` keeps one, its token list), and leaving is
  one O(1) unlink. While its watchdog is armed a parked timed wait is registered in the scheduler's suspended set, as
  a `sleep()` is, so `active_count()`, `dump()`, the abandoned-frame report and `destroy_all_suspended()` see it. A
  zero or negative timeout is one cooperative turn, as `sleep(0)` is. Nothing of the contract moves: the FIFO order,
  the hand-off priority (a receiver, then a select or timed receiver, then the buffer), what `close()` answers to each
  parked party, the documented drop of a resolved-then-abandoned `select`. Witnessed in
  `qb-io-test-system-channel-async` (no entry left after hundreds of timeouts and lost selects; no timer left armed
  after 128 waits won early against a 30 s deadline) and measured by `qb-io-bench-channel-timed`.

- **`channel<T>` instantiates whole for a `T` that only moves (Huly QB-1284).** `template class
  qb::io::async::channel<std::unique_ptr<int>>;` did not compile in 3.3.0: the copying `try_send(const T &)` and
  `register_select_waiter()`, whose state holds a `std::any`, were members of every channel. They now take part only
  where `T` copies. Nothing changes for a `T` that does: the same symbols and the same code.

- **`send_for()` on a move-only channel keeps its deadline beside a parked `recv_for()` (Huly QB-273).** A parked
  `recv_for()` registers as a select waiter for any `T`, and no send can hand a move-only value to one; in 3.3.0
  `send_for()`'s fast path counted it as a taker all the same, and the plain `send()` it took parked with no watchdog:
  a `send_for(v, 100ms)` beside a `recv_for(10s)` blocked until a `recv()` came, its timeout ignored. It now counts a
  select waiter only for a copyable `T`, parks timed, and times out.

- **A value handed to a receiver reclaimed before it reads it goes to a receiver parked since, not past it into the
  buffer (Huly QB-273).** In 3.3.0 the destructors of `recv()`'s and `recv_for()`'s awaiters pushed the value straight
  into the buffer: a receiver parked behind the reclaimed one stayed parked -- a lost wake -- while a capacity-0
  channel held the value. It now goes through the one hand-off first (a waiting receiver, then a select or timed
  receiver) and into the buffer only when nobody can take it.

- **`channel<T>`: a hand-off to a parked receiver whose copy or move throws leaves that receiver parked, first in
  line (Huly QB-1284).** A hand-off -- `send()`'s fast path, `try_send()`, the wake of a parked sender -- assigns the
  value into the first parked receiver's result, then takes that receiver out of the list: when the assignment throws,
  the exception is told to the party whose value it was and the receiver is still parked, first, for the next value.
  3.3.0 took the receiver out of the list before it assigned: after such a throw the receiver was parked in no list,
  and neither a later value nor `close()` woke it. Witnessed in `qb-io-test-unit-channel-sync-ops`
  (`AHandOffWhoseCopyThrowsLeavesTheReceiverParkedForTheNextValue`).

- **`channel<T>`: a parked sender's hand-off that throws is told to that sender, and the receive that made the room
  keeps its value (Huly QB-1284).** A receive that takes a value makes room, and the first parked sender's value is
  moved into it. When that move throws, that sender is resumed and its `send()` or `send_for()` rethrows the
  exception, the receive returns the value it took, and the room goes to the next parked sender. In 3.3.0 the
  exception left through the receive: `try_recv()` lost the value it had taken, a `recv()` that had taken one put it
  back at the end of the buffer, behind the values that followed it, and a receiver that had just parked was thrown an
  exception for a value that was never its own. For a `T` whose move cannot throw nothing changes: a sender's node and
  awaiter carry nothing more. One limit stays: a receive reclaimed before it resumed gives its value back from its
  destructor, where a move that throws ends the program. Witnessed in `qb-io-test-unit-channel-sync-ops`
  (`AParkedSendersThrowingHandOffIsToldToThatSenderAndTheReceiveKeepsItsValue`,
  `ATryRecvBeforeAThrowingHandOffReturnsItsValue`,
  `AReceiverThatParksAndWakesAThrowingSenderStaysParkedForTheNextValue`).

- **A select hand-off whose copy or move throws leaves the select parked (Huly QB-273).** In 3.3.0 the select waiter
  was taken off the channel before its `std::any` was built, so a payload whose copy or move threw left a
  single-channel `select()` parked for good, for a send that had failed. The value goes into its `std::any` first; the
  sender sees the exception and the waiter stays linked for the next send.

- **An empty write arm is answered by `eos` over TLS as over TCP: the stream hands no transport an empty write
  (Huly QB-1176).** `ready_to_write()`, or `publish()` with no operand, while nothing is queued is how a component
  asks to be told that its output has drained -- qbm-http's HTTP/1.1 and HTTP/2 servers close an idle connection that
  way, its WebSocket close path delivers a queued Close that way. In 3.3.0 `stream::write()` and `ostream::write()`
  handed the transport the empty buffer: a 0-byte `send()` answers 0 and the write path reported `eos`, but a 0-byte
  `SSL_write()` fails, the TLS socket returned -1, and the io layer read the failure through whatever errno the thread
  held last -- a would-block re-armed the write on every turn and `eos` never came, any other value disposed a healthy
  connection. Both now return 0 without calling the transport when nothing is pending, the TCP outcome on every
  transport. Nothing relied on the call: an empty `send()` or file write does nothing but report a connection already
  dead, which the read path reports as well. A TLS handshake still in progress is driven by the session's reads, and by
  an `output<>`'s own steps (the entry on the handshake of a started object, below). Witnessed in
  `qb-io-test-system-tls-text-roundtrip`: a TLS session that arms an empty write hears `eos` once, stays connected and
  answers the next line, the TCP twin the control.

- **A TLS client's first `read()` or `write()` after `n_connect()` begins the handshake (Huly QB-1284).** OpenSSL was
  given the socket's descriptor by `handshake_status()` and `connected()` alone: a first `read()` or `write()` answered
  -1 and sent nothing, in 3.3.0 too. Each now begins the handshake, as `handshake_status()` does. While the TCP connect
  is still under way, Windows refuses that step with ENOTCONN, which ended the connection, `handshake_status()` included:
  it is now a "try again", as on the other systems, and `handshake_wants_write()` says to wait for the socket's
  writability. A connect that failed tells its own error, on macOS too, where every send after it answers EPIPE and the
  system keeps the connect's error apart; the socket's `SO_ERROR` reads 0 once a call told it, except on Windows. Cases:
  `SslFirstStep` (`qb-io-test-system-ssl-context-handshake`),
  `AStepThatFailsWithABrokenPipeTellsTheErrorOfTheConnectThatFailed` (`qb-io-test-system-tls-read-wants-write`).

- **An object started on qb's TLS socket ends its handshake, whichever half and whichever side it is
  (Huly QB-1284).** Before anything was published, an `output<>` on the server's side left the ClientHello unanswered: its
  client waited for a first publication, and a server that publishes once its client is there waited for the client.
  3.3.0 answered it in one case, a TLS 1.3 client whose ClientHello was there before `start()`. An `input<>` or an `io<>`
  started on a connection `n_connect()` opened never sent its ClientHello, in 3.3.0 too, unless the program stepped the
  handshake itself. All three now drive it with TLS 1.2 and 1.3, under `pause_reading()` as well, whatever steps the
  program made before -- through the socket, or on the `SSL` object itself (`ssl_handle()`) --: a message the socket had
  no room for then is sent at the `start()`. `io<>` and `input<>` send that of a later handshake too, at the `start()` or
  at the `resume_reading()`; `output<>`, which reads nothing, at its next output, as before. A handshake that fails ends
  the object once, with its error. An `output<>` hears `eos` for its `start()` at once, as before; when the
  socket has no room for its first flight, `eos` comes once that flight has left. The steps its peer's messages ask for
  tell none, made again for want of room or not. `ssl::socket::read_wants_write()` says
  what the objects ask at `start()`: before the end of the first handshake it speaks of the step to make -- true from a
  connect until this side's ClientHello, and after a step the socket refused, whoever made it. A transport whose
  socket holds qb's TLS socket as a member keeps the earlier behaviour. As before, the connector steps the socket type
  it is given through that type's `handshake_status()`. Cases:
  `TlsHandshakeDrive` (`qb-io-test-system-tls-read-wants-write`), `AWriteOnlyTlsObject`
  (`qb-io-test-system-tls-text-roundtrip`), `SslBeginsHandshake` (`qb-io-test-system-ssl-context-handshake`).

- **On macOS a `sleep` or an `async::callback` no longer ends before its delay measured on `qb::mono_now()` (Huly
  QB-1181).** The event loop arms and fires every timer on its own clock, and in 3.3.0 on macOS that clock was
  `CLOCK_MONOTONIC` -- there the wall clock less the boot time: it steps by the microsecond and runs fast or slow with
  every correction the system's time daemon (`timed`) makes to the wall clock -- while `qb::mono_now()` (libc++'s
  `steady_clock`) reads `CLOCK_MONOTONIC_RAW`, the hardware counter, never corrected. Measured on an Apple M4: the two
  clocks 8.3 s apart, the loop's running 16.6 ppm fast after one correction, and during a +27.65 ms correction a 50 ms
  wait ended up to 27 µs early on `steady_clock`. The loop (qev) now reads `EV_MONOTONIC_CLOCK`:
  `CLOCK_MONOTONIC_RAW` on Apple -- the clock `steady_clock` reads, as `CLOCK_MONOTONIC` is on Linux and
  `QueryPerformanceCounter` on Windows -- so such a wait of `d` never ends before `d` on `qb::mono_now()`. A build
  whose `steady_clock` reads another clock (libstdc++ on macOS: `CLOCK_MONOTONIC`) defines it when it compiles the
  loop: `-DCMAKE_C_FLAGS=-DEV_MONOTONIC_CLOCK=CLOCK_MONOTONIC`. Timers across a system sleep behave as before:
  both clocks count it. The two deadlines qb-io measured on the wall clock, `with_timeout`'s idle time and the
  TCP connector's, are on the loop's clock too (Huly QB-1194, the next entry). `ev_now()`, the loop's wall-clock
  time, is re-read from the wall clock every half second and runs on the loop's clock in between, so on macOS it
  now drifts from the wall clock by the rate of a correction under way and moves back or forward by up to half a
  second times that rate at the next read (8.3 µs at 16.6 ppm), as it has on Windows since qb 3.2. The loop is
  cheaper on macOS -- on the M4, `qb-io-bench-timer-dispatch`: 1024 timers armed then drained 63.9 -> 55.9 µs, a
  `with_timeout` re-armed 23.6 -> 19.2 ns, a 1 ns `callback` from its arm to its fire 1007 -> 80 ns, the old clock's
  1 µs step a timer had to wait out -- and its pass is level on x86-64 (an i9-12900K under g++ 14). Witnessed by
  `ListenerTimerGate.TheLoopsClockIsTheClockOfMonoTime` (`qb-io-test-unit-listener-timer-gate`): a reading of the
  loop's clock between two of `qb::mono_now()` lies between them. `readme/0_foundations/time.md` says which clock the
  loop reads on each platform.

- **A step of the time of day no longer cuts `with_timeout`'s idle timeout or the TCP connector's deadline short, or
  stretches them (Huly QB-1194).** In 3.3.0 `with_timeout` dated an activity by the loop's time of day (`ev_now()`)
  and the async TCP connector its deadline by the system's (`ev_time()`): both the wall clock, so a step of it -- an
  NTP or `timed` `settimeofday`, a manual change -- between an activity and the timer's fire shortened an idle timeout
  by the step, or lengthened it, and moved a connect deadline, and each address's share of it, the same way. Both now
  read the clock the loop's timers run on: `updateTimeout()` and `setTimeout()` record a reading of `ev_clock_now()`
  -- one clock read where `updateTimeout()` made two -- and the time left is measured against the next one; the
  connector's deadline is `qb::mono_now()` plus the timeout, rounded to the nanosecond. On Linux the loop's clock
  (`CLOCK_MONOTONIC`) leaves a system suspend out, so these two deadlines now leave it out, as every loop timer does: a
  session idle before a suspend times out once its timeout has passed in running time, where the wall clock timed it
  out at the timer's first fire after the resume (on macOS the loop's clock counts a sleep). A fire with no activity
  recorded is the timeout and reads no clock. A connect timeout of `qb::duration::max()` is no deadline and arms no
  timer. No deadline of qb's library reads `ev_now()` any more. Witnessed in `qb-io-test-system-timeout-clock` and
  `qb-io-test-system-connector-clock`, which step the time of day the code reads, forward and back, through each of
  the connector's four constructors, and in the `EvSeam` cases of `qb-core-test-unit-time`. Measured on an Apple M4:
  `updateTimeout()` (`qb-io-bench-timer-dispatch`, `BM_WithTimeout_Rearm`) 19.2 -> 15.5 ns.

- **qb's event loop and another libev linked in one program each run their own code (Huly QB-1139).** In 3.3.0 the
  embedded copy of the loop (qev) exported libev's own names -- `ev_run`, `ev_loop_new` and the rest -- so a program
  that also linked a real libev, or any library that bundles one, held two definitions of each, and the link line
  chose: measured on ld64, a foreign archive linked first made qb's loop call the foreign `ev_loop_new` ("libev event
  loop cannot be initialized"), with a `duplicate symbol` warning and an exit of 0 from the linker; GNU ld and MSVC
  refuse the second definition. A real libev's `struct ev_loop` is not qev's, so where the link went through, the
  first `ev_run` was a memory corruption. The embedded copy now links every name it exports as `qb_` + libev's name
  (`qb_ev_run`): each declaration of `<qb/ev/ev.h>` carries that link name as an asm label, or, under cl, which has no
  such label, is an inline C++ function that calls the linked one. Source is unchanged -- code that includes qb still
  writes `ev_run`, and a libev program still ports with one include-path edit -- and so is the standalone qev. No name
  of the loop is a macro in a C++ unit, so a member, a function or a variable of the program called `ev_run` or
  `ev_now` stays its own (a C unit that cl compiles reads one `#define` per name). A translation unit that includes qb
  speaks qb's loop; one that does not reaches the other libev, and the two no longer share a link name. **With cl, a
  program that declares a function of the loop a second time, `extern "C"`, in a unit that includes qb's headers, no
  longer compiles (C2732); it removes the declaration.** The same holds for a second declaration of
  `ev_default_loop_ptr`, `extern "C"` or not (C2372), whose name is there an expression: `decltype(ev_default_loop_ptr)`
  is `ev_loop *&`. **With clang and clang-cl, a unit that declares a function of the loop itself and uses it before it
  includes qb's headers no longer compiles (`cannot apply asm label to function after its first use`), or, where that
  use is in a template, no longer links; it includes qb first, or removes the declaration.** Witnessed in
  `qb-io-test-unit-embedded-loop-prefix`, which links a stand-in libev before qb and checks both sides, in
  `qb-io-test-unit-embedded-loop-symbols`, which reads the built `libqb-ev` with the toolchain's nm, or dumpbin under
  MSVC, and fails on any exported `ev_*`, wepoll `epoll_*` or `SIGFPE_REQ`, a variable every libev defines on Windows
  and the embedded copy renames too (`cmake/check_symbol_prefix.cmake`, registered by `qb_add_symbol_prefix_test()`),
  and in `qb-io-test-unit-embedded-loop-names`, which compares the type of every name with its declaration and links a
  program's own `ev_*` names between a unit with qb and one without. qb promises no binary compatibility between
  versions: every object is rebuilt against the qb it links (`VERSIONING.md`).

- **A libngtcp2 built against another OpenSSL major than qb's disables QUIC at configure time instead of crashing at
  the first handshake, on Linux, macOS and Windows (Huly QB-1179, QB-1183, QB-1184, QB-1185).** In 3.3.0
  `FindNgtcp2.cmake` and `find_package(OpenSSL)` searched independently, and nothing compared the OpenSSL that
  `libngtcp2_crypto_ossl` links with the one qb found: after a Homebrew update moved libngtcp2 onto `openssl@4` while
  qb kept finding `openssl@3`, the configure and the build were green, and every QUIC binary loaded `libssl.3` and
  `libssl.4` and crashed in `SSL_set0_rbio` of `libssl.4` on an `SSL` of `libssl.3` before its first test (measured on
  macOS); MSYS2's packages, or an installer's OpenSSL DLLs beside vcpkg's, can load two majors on Windows the same
  way. `FindNgtcp2.cmake` now reads the OpenSSL the helper links from its dependency list and reports it
  (`Ngtcp2_OPENSSL_MAJOR` and `Ngtcp2_OPENSSL_CRYPTO_MAJOR`, with `Ngtcp2_OPENSSL_LIBRARY` and
  `Ngtcp2_OPENSSL_CRYPTO_LIBRARY` where the listing gives a path): `otool -L` on macOS, of the file its install name
  names (`otool -D`: what dyld loads, which after an upgrade that kept the old keg is the new library); `readelf -d` or
  `objdump -p` on ELF; on Windows, where the library found is an import library, the DLL it records -- in the `bin`
  directory beside its `lib` directory, vcpkg's and MSYS2's layout, or beside it -- through `objdump -p`,
  `dumpbin /DEPENDENTS` or `llvm-objdump -p`, OpenSSL naming its DLLs by major (`libssl-3-x64.dll`,
  `libssl-1_1-x64.dll`). qb reads its own `libssl` and `libcrypto` the same way (on Windows its side is its headers'
  major). Every libssl and libcrypto major read on both sides must be one: two majors disable QUIC with a warning
  naming each library and the remedy -- the `OPENSSL_ROOT_DIR` to pass where a path is known, the cached OpenSSL
  entries to remove (`LIB_EAY*` and `SSL_EAY*` on Windows), or `--fresh` -- and `QB_REQUIRE_FEATURES=ON` makes them a
  configure error. Two copies of one major -- a static `libssl` in qb beside the helper's shared one, or on macOS one
  major from two prefixes -- keep QUIC with a warning (measured to work on macOS). A static archive or a library no
  tool reads gives no answer, never a guess; a number that is not the release's major (FreeBSD's `libssl.so.30`) is
  compared as it reads, such hosts being outside the supported platforms; a parent project's own `FindNgtcp2` module,
  which defines none of these readings, is not compared. The files read are inputs of the configure, so a package
  update that rewrites, moves or removes one re-runs the check at the next `cmake --build` (Ninja, Unix Makefiles); a
  library replaced at the same path by a file older than the build directory is not seen by the build tool, and
  `qb-io-test-unit-ngtcp2-openssl-listing` reports it. vcpkg's triplet carries one OpenSSL: on Windows (vcpkg's
  ngtcp2 1.23.0 on OpenSSL 3.6.3, MSVC 19.51) QUIC stays enabled, silent. Not checked on Windows: qb's own libraries,
  an import library whose DLL is in neither place, a static triplet, which file of a DLL's name the loader takes at
  run time, and a DLL loaded by name at run time. An installed qb built with QUIC makes the same comparison at its
  consumer -- the libngtcp2 found through the `FindNgtcp2.cmake` installed beside `qbConfig.cmake`, against the
  OpenSSL the consumer links -- where 3.3.0 re-ran `find_dependency(Ngtcp2)` and compared nothing; what it reports is
  under Changed (Huly QB-1256). Witnessed in `qb-io-test-unit-ngtcp2-openssl-listing` (the reader, on recorded
  listings and on the host's own libraries), `qb-io-test-unit-quic-openssl-verdict` (the verdict on planted
  libraries, and the configure re-run with Ninja and Unix Makefiles) and `qb-io-test-unit-installed-quic-openssl` (an
  installed qb's consumers). `INSTALL.md` and `readme/3_qb_io/quic_transport.md` say so.

- **qb compiles the OpenSSL headers of the installation it found and links (Huly QB-1180).** On Homebrew,
  `-DOPENSSL_ROOT_DIR=$(brew --prefix openssl@4)` set every cache entry and the link to openssl@4 4.1.0, but in 3.3.0
  `-isystem /opt/homebrew/include` -- nlohmann_json's include directory, and GoogleTest's and Google Benchmark's from
  Homebrew -- came first on the compile lines, and `/opt/homebrew/include/openssl` is openssl@3's: every qb translation
  unit that includes an OpenSSL header compiled 3.5.9's headers against the 4.1.0 libraries, and OpenSSL 4.1's
  deprecations went unseen. The `-isystem` order is the link order, so qb-io now lists `OpenSSL::SSL` and
  `OpenSSL::Crypto` first and the header-only `qb-nlohmann`, whose directory is often the whole prefix, last;
  `qb_add_test()` and `qb_add_benchmark()` link the found OpenSSL first (`qb-found-openssl`, an interface target every
  directory sees), then GoogleTest or Google Benchmark, then the target's dependencies. Measured on macOS the same
  way: every translation unit that includes OpenSSL -- qb's, the qbm-http, qbm-pgsql and qbm-redis superbuilds' and
  the benchmarks' -- sees 4.1.0. Witnessed in `qb-io-test-unit-openssl-headers` (the headers' version is the
  configure's, the library run is of their major, and, where the found OpenSSL is not in a directory the compiler
  searches by itself, a decoy include directory whose `opensslv.h` is an `#error` stands first among the test's
  dependencies) and in `qb-io-test-unit-openssl-link-order` (qb-io's link order). A consumer's own target needs the
  same order, and an `-I` directory or `CPATH` holding the prefix outranks every system directory whatever the order:
  `INSTALL.md` says so.

- **qb's configure stops when its OpenSSL headers, libssl and libcrypto are not one major: a cache cleared in part
  configured and built a TLS that crashed (Huly QB-1190).** FindOpenSSL caches `OPENSSL_INCLUDE_DIR`,
  `OPENSSL_SSL_LIBRARY` and `OPENSSL_CRYPTO_LIBRARY` apart, so one removed from the cache while `OPENSSL_ROOT_DIR`
  moved to another OpenSSL is found there and the other two are kept. 3.3.0 compared nothing; on macOS with QUIC off,
  `cmake -U OPENSSL_SSL_LIBRARY -DOPENSSL_ROOT_DIR=$(brew --prefix openssl@4)` over an openssl@3 tree configured and
  built green with the 3.5.9 headers, `libssl.4` and `libcrypto.3`, and `qb-io-test-system-ssl-socket-loopback` and
  `-tls-peer-verification` crashed (SIGSEGV); `libssl.3` with `libcrypto.4` crashed both (SIGBUS); the 4.1 headers
  over the 3.5.9 libraries failed to link. `_qb_check_openssl()` (`cmake/qbOpenSSL.cmake`) now reads the libssl and
  the libcrypto as the QUIC check reads libngtcp2's -- on macOS the file the install name names -- and compares the
  number each file name carries with the one the headers name their libraries with (`OPENSSL_SHLIB_VERSION`,
  `SHLIB_VERSION_NUMBER` on 1.1, else the release's major: a build may number its libraries apart, as quictls names
  3.1's `libssl.so.81.3`); when they are not one, the configure stops, naming the three entries, their paths and
  majors, and the remedy -- remove all three from the cache, or `--fresh` -- whatever `QB_REQUIRE_FEATURES` says: a
  cache that contradicts itself, not a missing feature, and a build without TLS is not what was asked for. A static
  archive, or a library no tool reads, takes its headers' major. Compared on Linux and macOS, where a library's file
  name carries that number; not on other systems (FreeBSD names OpenSSL 3's `libssl.so.30`) nor for LibreSSL (its
  libssl and libcrypto are numbered apart), which the configure says, and not on Windows. Headers older than qb's
  minimum, OpenSSL 3.0, whose majors disagree are refused for their age instead (Huly QB-1213, under Changed). The
  files read are inputs of the configure, the install names on macOS included, so a package update is checked again
  at the next build. Witnessed in `qb-io-test-unit-quic-openssl-verdict`, on planted libraries: each shape above,
  beside a libngtcp2, without one and with QUIC off; a static and an unread library; the remedy, by `-U` and by
  `--fresh`; LibreSSL and another system not compared; and, with Ninja and Unix Makefiles, a libcrypto or
  `opensslv.h` rewritten onto another major stopping the next build until it is back.

- **A build directory whose OpenSSL, libngtcp2, Argon2, zlib, zstd or brotli an update removed searches it again
  instead of failing for good; found nowhere else, the configure stops and names it (Huly QB-1185, QB-1192).**
  Homebrew's searches cache versioned Cellar paths -- pkg-config gives
  `/opt/homebrew/Cellar/argon2/20190702_1/lib/libargon2.dylib`, and likewise brotli's -- and the cleanup after an
  upgrade removes them. In 3.3.0 the next `cmake --build` stopped on "missing and no known rule to make it" (Ninja)
  or "No rule to make target" (Make), every time, and an explicit reconfigure kept the cached paths (a `find_*` call
  never searches a cached value again) and failed at generate ("Imported target ZLIB::ZLIB includes non-existent
  path"). A path the search itself found is now recorded; when its file is gone the entry is searched again,
  pkg-config asked again, and when the package this build directory had found is not found any more, the configure
  stops, naming each entry still missing and the way out -- `QB_WITH_SSL=OFF` for OpenSSL, `QB_WITH_QUIC=OFF` for
  libngtcp2, `QB_WITH_ZSTD=OFF`, `QB_WITH_BROTLI=OFF`; for zlib, `QB_DEPS_FETCH_FALLBACK=ON` with `QB_INSTALL=OFF`, or
  `QB_WITH_COMPRESSION=OFF`; for Argon2, which has no switch, `-DCMAKE_DISABLE_FIND_PACKAGE_Argon2=ON` -- and keeps
  stopping until a search finds it, its feature is turned off or the build directory starts afresh: a build directory
  that had a library does not lose it silently (`QB_HAS_ARGON2` is a public compile definition). Every file a search
  produced -- each library, and each include directory's header -- is an input of the configure, so the removal
  re-runs it at the next build. A package this build directory never had (a stray header without its library) stops
  nothing, nor does one turned off (`CMAKE_DISABLE_FIND_PACKAGE_<Package>`), a zlib qb builds from source
  (`QB_DEPS_FETCH_FALLBACK`, in a build that installs nothing) or a parent project provides (its `ZLIB::ZLIB`, which
  qb then links), nor a libngtcp2 this build's QUIC did not link. A path set by hand or by a parent project is kept as
  given, the configure saying how to search for it again, and is no input of the configure, except what the OpenSSL
  checks read, an input whoever set it: libssl, libcrypto and `opensslv.h`, and libngtcp2's crypto helper where QUIC
  is compared (a superbuild that rebuilds one re-runs qb's configure). An include directory counts as gone when the
  header its search looked for is, though the directory stays (a shared prefix from which a package's removal took
  its headers). A static OpenSSL whose libraries name zlib has FindOpenSSL search zlib itself (CMake 3.26 and later):
  what that search finds is recorded and its files are inputs even with compression off, and that zlib, lost and found
  nowhere else, stops the configure, naming it and the ways out (another zlib, `QB_WITH_SSL=OFF`, or another OpenSSL
  with its three entries removed from the cache). OpenSSL is not searched again on Windows. A build directory configured
  by 3.3.0 has recorded nothing and keeps its paths until one `--fresh`. Witnessed in `qb-io-test-unit-found-libraries`
  and `qb-io-test-unit-quic-openssl-verdict`, which drive the searches on planted libraries with Ninja and Unix
  Makefiles, and on a real qb tree over copied Homebrew kegs, where an upgrade with the old kegs removed re-ran the
  configure at `cmake --build`, which found the new kegs and linked.

- **An installed qb searches again, at its consumer, a library an update removed -- Argon2, zlib, zstd, brotli, OpenSSL
  and libngtcp2 -- instead of leaving that consumer's build broken for good (Huly QB-1201).** The consumer of an
  installed qb has a build directory of its own, where 3.3.0's generated `qbConfig.cmake` ran `find_dependency()`
  through the Find modules shipped beside it, and CMake's FindZLIB and FindOpenSSL, with nothing of the kind: on
  macOS, with a qb built against Homebrew kegs and installed, a consumer configured and built on it, then each keg
  upgraded and the old one removed, the consumer's next build stopped on "'.../Cellar/argon2/1/lib/libargon2.dylib',
  needed by 'consumer', missing and no known rule to make it", and likewise for zstd, brotli, zlib, OpenSSL and
  libngtcp2; an explicit reconfigure failed at generate ('Imported target "qb::core" includes non-existent path').
  `cmake/qbFoundLibraries.cmake` is now installed beside `qbConfig.cmake`, always, and `qbConfig.cmake` runs the
  searches of qb's own configure (above) around each `find_dependency()`: in the consumer's build directory a path a
  search found is recorded, searched again when its file is gone (pkg-config asked again), and each file a search
  produced is an input of the configure, so the next `cmake --build` re-runs it, finds the new version and links it
  (not under Xcode, whose build checks only the inputs that still exist: there, reconfigure); libngtcp2's module
  searches its own entries whenever it runs, and the files it recorded are inputs there too. A library that build
  directory had, lost and found nowhere else, makes `find_package(qb)` report qb not found -- naming each entry still
  missing and the way out, another copy of the library, its feature being compiled into qb -- under the name the
  consumer asked for: a consumer that requires qb stops on it. OpenSSL's search asks for libssl and libcrypto both,
  unless the consumer made `OpenSSL::SSL` itself, when libcrypto is all qb needs. A path set by hand or by a parent
  project is kept as given and is no input, and so is a path a configure with 3.3.0 cached, which recorded nothing
  (`--fresh` once has it searched); a library the consumer found before it asked for qb -- each imported target qb
  links of it exists -- is left as it is; a package never found fails as before; OpenSSL is not searched again on
  Windows. zlib is now searched before OpenSSL there, since FindOpenSSL searches zlib itself for a static OpenSSL that
  links it (CMake 3.26 and later), and that zlib, lost and found nowhere else, is reported where the generate would
  fail on the `ZLIB::ZLIB` OpenSSL links, naming neither. A package these searches find is left marked for
  FeatureSummary as `find_dependency()` leaves it -- a dependency of qb's, unless the project found it itself first --
  where 3.3.0's probes marked Argon2, zstd, brotli and libngtcp2 the project's own. The consumer's module path is
  restored on every path this file decides, a reported loss included. Every installed `qbConfig.cmake` also carried
  `configure_package_config_file()`'s init block twice -- a comment named its token, which was expanded too
  (harmless, the same values); the comment no longer does. The install docs now name `FindZstd.cmake` and
  `FindBrotli.cmake` among the modules installed. Witnessed on macOS on a real install over copied kegs, for each of
  the six packages, and in `qb-io-test-unit-found-libraries` (Ninja and Unix Makefiles).

- **qb's test certificates are made by the openssl command of the OpenSSL qb found, not by whichever is first on PATH
  (Huly QB-1175).** In 3.3.0 the generator took `find_program(openssl)`: on a Mac where qb built against openssl@4
  4.1.0 while the command on PATH was openssl@3's 3.5.9 (and `/usr/bin/openssl` is LibreSSL 3.3.6), the certificates
  came from 3.5.9. `_qb_openssl_command()` (`cmake/qbOpenSSL.cmake`) takes an `OPENSSL_EXECUTABLE` already set -- by
  hand, as qb's CI lanes pass it, by a parent project's variable, or by a `find_program()` -- as given (an empty one
  makes no certificates, `NOTFOUND` is none); else the first that makes a certificate here (a `req -x509` run: an
  OpenSSL without its `openssl.cnf` answers `version` and then fails `req`) of the one in the `bin` directory beside
  the found OpenSSL's include directory, the default search's, and PATH's. Cross-compiling, the found OpenSSL's
  command is the target's and is not tried, the default search is not re-rooted into the target's root, and a
  target's binary it finds is taken only if it makes a certificate here. It is searched at every configure, so that it
  follows qb onto another OpenSSL; when none makes a certificate, the generation is skipped. qb keeps its choice as
  the `OPENSSL_EXECUTABLE` cache entry, under a help string of its own, where there is no other entry: a
  `find_program(OPENSSL_EXECUTABLE)` run after qb in the same build takes it, and the next configure chooses again;
  edited in place (ccmake, cmake-gui, `CMakeCache.txt`), it is a command named. An entry an older configure's
  `find_program()` left is taken as given and said once, and `-U OPENSSL_EXECUTABLE` lets qb choose. The configure
  names the command it uses: "SSL certificate generation enabled (OpenSSL 4.1.0 ...,
  /opt/homebrew/opt/openssl@4/bin/openssl)". Witnessed in `qb-io-test-unit-quic-openssl-verdict` (each choice on
  planted prefixes) and in `qb-io-test-unit-openssl-command` (the choice made again on the host, each candidate's
  `req` run, and the chosen command checked to run).

- **qb and its TLS and QUIC tests build and pass against OpenSSL 4.1 (Huly QB-1178).** OpenSSL 4.1.0 no longer matches
  a host name against the subject `commonName` by default (RFC 9525): a certificate with no `subjectAltName` of the
  type checked used to be matched on its CN, and is now refused for its name. `X509_CHECK_FLAG_ALWAYS_CHECK_SUBJECT`
  makes the check read the CN again, more widely than the old fallback did, and qb does not set it. 3.3.0's test
  certificates named their host in the CN only -- the committed `tests/io/system/resources/ssl` pair and every leaf
  `qb::io::test::generated_identity` issues -- so on a host with OpenSSL 4.1 the positive hostname cases of
  `qb-io-test-system-ssl-socket-loopback`, `-tls-peer-verification` and `-quic-handshake` failed (nothing was
  accepted that should not be). The committed certificate is reissued from the same key with `subjectAltName =
  DNS:localhost, IP:127.0.0.1, IP:::1`, valid from 2026-01-01 (a host whose clock runs behind does not see it as not
  yet valid) to 2046-01-01, and a generated leaf names its CN in a `subjectAltName` too:
  `SSLFixtures.TheLocalhostCertificateNamesItsHostInItsSubjectAltName` and
  `TlsPeerVerification.AGeneratedLeafNamesItsHostInItsSubjectAltName` pin both on every OpenSSL. OpenSSL 4.1 also
  deprecates `ASN1_STRING_length()`, which `src/qb/io/tcp/ssl/socket.cpp` called: it reads an `ASN1_STRING`'s length
  through `ASN1_STRING_get_length()` from 4.1 on and through `ASN1_STRING_length()` before it, behaviour unchanged,
  and the tests no longer call `ASN1_STRING_set()`, so qb and its suite build without a deprecation warning against
  the 4.1 headers. `readme/3_qb_io/ssl_transport.md` says the SAN is required. An application whose server
  certificate names its host only in the CN is refused by OpenSSL 4.1 clients, whatever framework they use.

- **qb compiles without a warning on arm64 under g++'s optimised builds.** In 3.3.0 a same-core `reply` copied its
  event's tail behind a test of the event's size, and g++ read the one case it could not exclude -- an event of no
  bucket, which no event is -- as a copy of 2^64 - 24 bytes: `-Wstringop-overflow` on every optimised g++ build of a
  target without SSE2. That path holds exactly one bucket, so the copy is now that bucket's constant size with no
  test, asserted in debug builds. x86-64 builds, which take the SSE2 path, are unchanged.

- **A wake delivered after the thread's loop is destroyed no longer rebuilds a scheduler inside the destroyed
  listener (a regression of 3.3.0, Huly QB-1246).** A `channel` with static storage and a parked waiter is closed by
  its destructor after the main thread's `listener::current`. In 3.3.0 its wake found no scheduler bound and bound the
  listener's: `coro_scheduler()` on a destroyed object, a scheduler built there and bound as the thread's current
  one, the frame queued in it for ever. 3.2.1 dropped that wake. It is dropped again, and so is every hand-over made
  after the thread's loop is gone.

- **A coroutine frame, an io object or a raw watcher destroyed after its loop no longer stops its watcher on freed
  memory (Huly QB-1246).** In 3.3.0 a `task` with static storage parked on `sleep()`, `wait_readable()`,
  `coro_with_timeout()`, `when_any()`, `when_all()`, `make_cancellable()` or `with_deadline()` and destroyed after the
  main thread's listener stopped its watcher on the freed loop: a heap-use-after-free in `ev_timer_stop` or
  `ev_io_stop` under AddressSanitizer, SIGSEGV at exit in a g++ Release build for the socket wait, an access violation
  at exit on Windows for the timeout. So did a frame parked on a temporary `listener`'s loop and destroyed after that
  listener. The loop now detaches its watchers when it is destroyed, and the timeout awaiters stop their timer on the
  loop they armed instead of asking the listener for it.

- **A closure that posts or defers again from its own destructor no longer keeps a thread from exiting (Huly
  QB-1246).** In 3.3.0 `clear()` destroyed the loop-owned handlers while any was registered, and dropped the deferred
  callbacks while any was queued: a callback whose closure's destructor posted another `async::callback`, or deferred
  again, kept either loop running for ever -- at `clear()`, and at the thread's exit. The owners it destroys are now
  budgeted (sixteen times what was registered when the drain began) and the deferred drop takes sixteen turns; past
  them a handler is detached with its owner left alive, and a deferred callback is given up, never run. A
  `reset_coro_scheduler()` called from inside the teardown it runs -- from a coroutine local's destructor -- does
  nothing, where it freed the scheduler in the middle of that teardown.

- **The select backend passes no null pointer to `memcpy` while no descriptor is watched (Huly QB-1246).** In 3.3.0
  UndefinedBehaviorSanitizer stopped every program at its first loop pass under `QB_EV_BACKEND=select`
  (`ev_select.c`): the descriptor vectors are null, and their size 0, until a descriptor is watched.

- **`listener::reset_coro_scheduler()` asked from one of the scheduler's own coroutines does nothing and says so (Huly
  QB-1246).** Called from a coroutine body its scheduler's drain resumed, it deleted the scheduler under its own
  `run_ready()`, which went on reading it: a heap-use-after-free, in every release that has the function. Called from
  a coroutine qb-core resumed inline -- an `ask` continuation, an actor's `onInit()` -- it abandoned every coroutine
  the scheduler owned, its own root included. It now leaves the scheduler in place and prints one line on stderr
  (`WARNING: qb listener::reset_coro_scheduler() was asked from inside one of its scheduler's own coroutines ...
  IGNORED ...`); reset it once the coroutine has returned. Asked from a coroutine local's destructor while
  `recycle_coro_scheduler()` -- the end of a `VirtualCore` -- was destroying that coroutine, it freed the scheduler
  under its own `recycle()`; it does nothing there either, silently, as inside a reset. `~listener` still ends its
  scheduler whatever is executing, which is how `exit()` in a coroutine body abandons. Witnessed in
  `qb-io-test-unit-scheduler-teardown-orders`.

- **The line of an abandoned scheduler is written straight to stderr (Huly QB-1246).** In 3.3.0 it went through
  `qb::io::cerr()`, whose mutex has static storage, then `std::cerr`: a scheduler destroyed among the destructors of
  the objects with static storage -- where the line is now printed above all, for a scheduler destroyed after its
  thread's loop -- may find neither there any more. It is one preformatted line written with `fputs`, in every
  order, as qb's named stops are: no lock of qb's, no C++ stream, no allocation. A program that swapped `std::cerr`'s
  buffer no longer captures that line; the process's stderr carries it.

- **The Linux CI installer adds apt.llvm.org's repository itself, with the archive key it ships, and rides out a host
  that does not answer (Huly QB-1283).** In 3.3.0 `scripts/ci-install-linux-dependencies.sh --llvm-clang` (or
  `--llvm-format`) fetched apt.llvm.org's `llvm.sh` unpinned and ran it as root; its check of the repository, a
  `wget --method=HEAD --timeout=15 --tries=3`, reports any failure as "Distribution ... is not supported" (exit 2), so
  a name lookup or a TLS handshake that did not complete once ended the job, and the key it installed was trusted for
  every source. The script now writes the source itself, `zz-apt.llvm.org.list` (read after the host's lists), with
  `signed-by`: the key trusted for that source alone. The key is not fetched: `scripts/llvm-snapshot.gpg.key` is
  apt.llvm.org's archive key, dearmored only when gpg reads exactly one primary key in it, of the fingerprint
  apt.llvm.org publishes (`6084F3CF814B57C1CF12EFD515CF4D18AF4F7421`), valid -- not expired, not revoked, able to
  sign. apt fetches the suite's index with its own retries, and what it prints decides: a refusal -- a suite the host
  does not publish, a 4xx other than 408 and 429, apt refusing the source's entries together -- and a key error
  (gpgv's `W: GPG error`, sqv's `W: OpenPGP signature verification failed`, the keyring that did not verify named) are
  told at once with apt's line; a suite served unsigned and every other failure (an index whose size or hash is not
  the one the InRelease gives, a Release not valid yet, a 5xx, a 408 or 429, a fetch nothing answered, apt's lock, a
  time-out) are asked again, three fetches at most, 10 s then 20 s apart, the third naming the host and the URL. A
  package is installed only when its candidate is the suite's of that source, never a higher version from elsewhere.
  A host that already lists the source is read before apt's general update, as apt reads it, whatever spelling of
  the URI and the suite apt keys as that source: an entry that trusts it unverified (`trusted=yes`), weakens its
  verification (`allow-insecure`, `allow-weak`, `allow-downgrade-to-insecure`), or whose keyring holds another key,
  more than one, or a pinned key no longer valid is refused by name before any network, and so is an entry whose URI
  names the host before its path while the script reads another host in it; a one-line file apt refuses whole stops
  the step at once, naming the file, the line and apt's words. A `deb` entry `signed-by` a keyring of the pinned key
  alone is reused, nothing written beside it and the host's file never touched (apt refuses a second entry of a
  source under another keyring); one with no `signed-by` (`llvm.sh`'s own line) is named in a warning. apt's general
  update is asked three times at most, 15 s then 30 s apart. A failure removes the script's source again, and the
  script's list of an earlier run, set aside before the general update, is put back unless a reused host entry was
  proven. The list is written 0644 whatever the caller's umask. It installs what `llvm.sh` installed -- clang, lldb,
  lld and clangd of `LLVM_VERSION` -- and clang-format when asked; the version is a released branch's.
  `scripts/test-ci-linux-dependencies.py` holds each of these against a stubbed apt, sudo and network, in the `cmake`
  workflow; every Linux lane of qb that installs clang or clang-format goes through the script.

- **A call of `qb::crypto` or `qb::jwt` that OpenSSL refuses leaves none of its entries in the thread's OpenSSL error
  queue, and one that succeeds runs what it ran in 3.3.0 (Huly QB-1284).** `qb::crypto`'s members end their message with
  OpenSSL's reason ("Failed to finalize decryption: ...", "RSA signing failed: ...", "Key derivation failed: ..."). In
  3.3.0 a refused call named the queue's oldest entry and took that ONE entry off; what else it had queued stayed on the
  thread, and the members that name no reason left everything: a signature that does not verify left up to three entries
  ("invalid padding", "padding check failed", "RSA lib"), a 512-bit key asked for a SHA-512 signature one ("RSA lib"),
  `pbkdf2()` and `derive_key()` given a count of 0 one ("invalid iteration count"), a digest no provider serves two
  for `evp()` and the stream forms and one for each iteration of a string form ("unsupported", "initialization
  error"). OpenSSL 3 reads that queue in `SSL_get_error()`: on such a thread a TLS session of the
  program that only had to wait for its peer read `SSL_ERROR_SSL`, and was closed. Now:
  - A call that succeeds makes no call into the queue, and OpenSSL queues nothing for a call it serves with every
    allocation granted: the queue is as the call found it -- what the program or a failed TLS call left there, in
    order, under its marks; over a full queue, an entry OpenSSL queues and takes back inside the call costs the oldest.
    A census case holds it for every call. It runs what it ran in 3.3.0: counted (x86-64, OpenSSL 3.5.7, g++ 14.2 and
    clang 19.1), a 64-octet AES-256-CBC or ChaCha20-Poly1305 decryption runs the instructions of 3.3.0 one for one
    (5 406 and 7 770 with g++). `md5()`, `sha1()`, `sha256()` and `sha512()` of a string, which ignored OpenSSL's
    answer, read it: four instructions a call. With more than one iteration the three SHA digests, of a string or a
    stream, run on one context: 3.3.0 called a one-shot for each iteration, which fetched the digest and allocated a
    context every time. SHA-256 at 2, 16 and 10 000 iterations runs some 9.8 thousand, 47.6 thousand and 27.0
    million instructions where it ran 12.1 thousand, 81 thousand and 49.2 million, and OpenSSL has nothing left to
    refuse in the middle. MD5's one-shot neither fetches nor allocates (964 instructions an iteration), and stays; a
    stream's digest reads OpenSSL's answer once for each 128 KiB it reads. A stream digest OpenSSL refused -- the empty
    string these calls answer -- is no longer iterated: with `iterations` above 1, each iteration wrote a whole digest
    where that empty string starts, past its end for every digest longer than the string's own buffer.
  - A call OpenSSL refuses with a reason in the queue -- with an exception, or told by value: a signature that is well
    formed and does not verify, `pbkdf2()`'s empty key, an empty stream digest -- reads the queue's OLDEST entry and
    leaves the queue EMPTY (see Changed). From a queue
    that was empty, that entry is the call's own first, and the message is 3.3.0's, word for word: "rsa routines::digest
    too big for rsa key", "DECODER routines::unsupported" for a key whose DER is broken, "Provider routines::bad
    decrypt" for a padding, "wrong final block length" for a short last block -- one exception type for the last two,
    and the same work whatever the plaintext held. A call that queued nothing names OpenSSL's text for no error,
    `hmac()` given an empty key.
  - An AEAD tag that does not verify (`decrypt()`'s empty result, `verify_token()`, `decrypt_with_metadata()`,
    `ecies_decrypt()`), which a peer sends at will, and an ECDSA signature that is not DER run 3.3.0's code: OpenSSL
    queues nothing for them (3.5.7, 3.5.10, 3.6.3, 4.0.3), no call is made into the queue, and what the program held
    there stays, marks included. OpenSSL from 4.1 queues one entry for such a tag ("Provider routines::bad decrypt",
    read on 4.1.1): the queue's newest entry is taken away when it is that one, and only then. A build against any
    OpenSSL 4 makes that look -- one built against 4.0 runs on a 4.1 library with qb not built again --, one call for
    a refused tag; a build against OpenSSL 3, whose library never queues it, makes none. An entry of the program's
    that says the very same, left the queue's newest before a refused tag, is not told from OpenSSL's by that look,
    unless it carries a mark: such an entry was there before the call, and stays with its mark.
  - The queue is emptied before the exception's text is built: an allocation refused there leaves neither an entry nor a
    mark.
  - Not reached, in 3.3.0 as now: a call OpenSSL serves can leave an entry of OpenSSL's when an allocation was refused
    inside it and OpenSSL went on without it (`hmac()`, `hkdf()`, a key pair, a signature, its check), and so can a
    refusal that leaves the queue alone. Taking it off would need a read of the queue on every call that succeeds.

  Witnessed in `qb-io-test-unit-crypto-reachable-edges` (`CryptoOpensslErrorQueue`:
  `ARefusedDecryptNamesTheQueuesOldestEntryAndLeavesItEmpty`,
  `ARefusalOpenSslQueuedNothingForLeavesTheQueueAsItWas`, `ARefusedTagsOwnEntryIsTakenAwayAndNoOther`,
  `ARefusedTagLooksAtTheNewestEntryInABuildAgainstOpenSsl4AndNowhereElse`,
  `AKeyOperationNamesTheQueuesOldestEntryAndLeavesItEmpty`, `ARefusalThatNamesNoReasonLeavesNothingEither`,
  `NoCallThatSucceedsLeavesAnEntryOrTakesOne`; `CryptoReachableEdgesTest`: `AnIteratedDigestIsTheDigestOfTheDigest`,
  `AStreamDigestOnePartOfWhichIsRefusedIsEmpty`), `qb-io-test-unit-crypto-primitives`
  (`CbcFailureLeavesTheQueueEmptyAndNamesItsOldestEntry`, `CbcSuccessKeepsTheCallersOpenSSLError`) and
  `qb-io-test-system-tls-close-notify`
  (`ACryptoFailureAfterAFailedTlsCallOnTheThreadNamesTheOldestEntryAndEmptiesTheQueue`).

- **`ec_sign()`, `rsa_sign()` and `ed25519_sign()` return a signature or throw when OpenSSL is refused an allocation
  (Huly QB-1284).** With an allocation of its DER encoder refused, libcrypto's ECDSA answers success with a length of 0
  at the call that asks the signature's length and of 4294967295 at the one that signs (OpenSSL 3.0 to 4.0):
  `ec_sign()` returned that many octets, 72 that verify nothing or, with no memory coming back, none at all, as in
  3.3.0, and so did `ed25519_sign()` handed the PEM of an EC key, which signs with the key its PEM holds. A length of 0,
  or past the room given for the signature, is now a refusal: the call throws. Witnessed in
  `qb-io-test-unit-crypto-refused-allocation`, where each allocation is refused in turn
  (`ASignatureIsARealOneOrAnException`; `ACallOpenSslRefusesForWantOfMemoryLeavesNothing` and
  `AFailureWhoseTextCannotBeBuiltLeavesNeitherEntryNorMark` hold the queue of the entry above through the same
  refusals, OpenSSL's allocations and the program's).

- **`verify_password()` throws when it could not judge the password, instead of answering false (Huly QB-1284).** Argon2
  takes 64 MiB to judge a password `hash_password()` hashed. With no memory left for them, or no thread for a hash that
  asks for lanes, it judged nothing and `verify_password()` answered false, as in 3.3.0: the right password was a wrong
  one while the host was short of memory. It now throws `std::runtime_error` with Argon2's reason, as `hash_password()`
  does. A build without Argon2, whose PBKDF2 or base64 OpenSSL refuses memory to, throws as well. Everything else is
  answered as before: false for a wrong password, for a text that is no hash and for a length past INT_MAX. Witnessed in
  `qb-io-test-unit-crypto-refused-allocation` (`ARightPasswordIsNoWrongOneForWantOfMemory`,
  `ARightPasswordIsNoWrongOneForWantOfAThread`).

- **The `error()` of a refused `ssl::Context` setting names the OpenSSL error of its own call, and the thread's OpenSSL
  error queue keeps what the call found there -- where OpenSSL does not empty it, or drop its oldest past 15 entries,
  itself (Huly QB-1284).** The configuration calls (`min_version()`, `max_version()`, `trust()`, `trust_system()`,
  `identity()`, `alpn()`, `ciphers()`, `ciphersuites()`, `curves()`, `dh_params()`) named the queue's NEWEST entry in
  `error()`, whoever queued it, then emptied the queue whole, as 3.3.0 documented ("The thread's OpenSSL error queue is
  emptied after a refused call"). OpenSSL refuses an unknown group with nothing queued (3.0.2, 3.5.7 and 3.6.3,
  measured): `curves("not-a-curve")` after a handshake that failed on the thread read "SSL_CTX_set1_curves_list failed:
  wrong version number", and the entries that failed call left for the application, and the application's own, were
  gone. A refused call now names the newest entry it queued itself, or no reason when it queued none, and every call
  removes what it queued, refused or not; the entries and the marks it found stay. OpenSSL empties the whole queue
  itself in two loaders: its certificate-chain loader before it reads, so
  `identity()` and `Context::server()` leave the queue empty, refused or not; its default store's loader, by OpenSSL's
  source (no case holds it), once it loaded, so `trust_system()` and `Context::client()` leave it empty when they
  succeed. What a call queued is told from what it found by a mark on the newest entry found, and by OpenSSL's count
  of the entries above it (`ERR_count_to_mark()`, OpenSSL 3.2 and later; 3.0 and 3.1 by what the newest entry says and
  where OpenSSL keeps it, the mark asked for when the two cannot be told apart so). Told by what the entry says alone,
  a refusal that repeats the very entry the thread already held named no reason -- the same line of OpenSSL, the same
  words: after the program's own identical call, or qb's `ssl::set_cipher_list()`, which answers a bool and leaves
  OpenSSL's reason in the queue --; a newest entry with no code took no mark, and the end of the call then removed
  what it had found. `Context::client()` and `Context::server()` make their `SSL_CTX` under the same scope as their
  first setting: when OpenSSL refuses it, the empty context says why in `error()` and the queue is as it was found,
  where it had no error to tell and left OpenSSL's entry on the thread, as in 3.3.0. `Context::server()` also says
  why, and is not `ok()`, when OpenSSL refuses to attach the state that carries the context's role: it said `ok()`,
  as in 3.3.0, and `alpn()` then made a state with the client's role -- the server offered its protocols as a client
  does and selected none. Witnessed in `qb-io-test-system-tls-accept-queue`
  (`AContextOpenSslRefusesToMakeSaysWhyAndLeavesTheQueueAsItFoundIt`,
  `AContextMadeWithAnAllocationRefusedKeepsItsRoleOrSaysWhy`) and
  `qb-io-test-unit-ssl-context-guards`
  (`ARefusedConfigurationNamesItsOwnReasonAndLeavesTheQueueAsItFoundIt`, with `ciphersuites()` and `dh_params()`;
  `AServedConfigurationLeavesTheQueueAsItFoundIt`; `ARefusalNamesItsReasonWhenTheThreadAlreadyHoldsTheSameOne`;
  `AnIdentityRefusedAfterTheSameRefusalNamesItsReason`;
  `IdentityAndAServerContextEmptyTheQueueAsOpenSslsChainLoaderDoes`;
  `ErrorScopeRecognizesAReplacementAtTheSameAddress`) and `qb-io-test-unit-crypto-reachable-edges`
  (`AScopeNamesAnEntryThatRepeatsTheOneItFound`, `AScopeNamesWhatACallQueuedAfterItEmptiedTheQueue`,
  `AScopeKeepsWhatItFoundUnderAnEntryWithNoCode`).

- **`ssl::Context::client()` and `ssl::Context::server()` free their `SSL_CTX` when an allocation is refused (Huly
  QB-1284).** Each made the context with OpenSSL, asked for the state qb keeps on it, and only then handed it to the
  shared pointer that frees it: with that state refused, `std::bad_alloc` left the call and nobody freed the context
  nor what OpenSSL had made for it, some 15 KB with OpenSSL 3.5, in 3.3.0 as here. The context is now owned before its
  state is asked for. Every client that makes its own TLS context reaches it: a `Context::client()` of the program's, an
  HTTPS client of qbm-http. Witnessed in `qb-io-test-unit-ssl-context-alloc`, each allocation of the two calls refused
  in turn and the contexts alive counted by OpenSSL's own callbacks: red before.

- **A polymorphic class that is a qb-io component is constructed without a report from clang's `-fsanitize=vptr` (Huly
  QB-1284).** `tcp::client` (standalone, and a server's session), `udp::client`, `udp::server`, `file` and a QUIC
  stream session attach the protocol their derived class declares from their own constructor --
  `switch_protocol<typename _Derived::Protocol>(static_cast<_Derived &>(*this))`, which is why `protocol()` is usable
  in the derived constructor's body --, and `base<>` registers its derived object as its event's handler the same way.
  The reference names an object under construction and is only kept: by the protocol's constructor, by the
  registration. clang's vptr check reads the object's vptr at that cast, and during the base's construction the vptr
  still names a base constructed before it, or nothing: a program of the canonical shape, `class C : public qb::Actor,
  public qb::io::use<C>::tcp::client<> { using Protocol = ...; };`, built with clang 19 and `-fsanitize=undefined`,
  printed "runtime error: downcast of address ... which does not point to an object of type 'C'" at qb's own line for
  every such object, and stopped there under `-fno-sanitize-recover`. clang's `undefined` group holds `vptr` through
  clang 20; from clang 21 the check is asked for by name (`-fsanitize=undefined,vptr`). Those seven functions --
  six constructors and the QUIC stream session's `attach_protocol_if_declared()`, which its three constructors call --
  now carry `QB_NO_SANITIZE_VPTR`, a new macro of `qb/utility/branch_hints.h`: clang's `no_sanitize("vptr",
  "cfi-derived-cast")`, nothing on any other compiler. The second check asks the same question of the same cast in a
  program built with `-fsanitize=cfi`, and stopped it there. The macro takes the two out of those functions alone; every
  other check runs in them, every other function keeps the two, and no signature or behaviour changes. g++ 14 puts no
  vptr check on a reference downcast and reported nothing; clang-cl refuses `-fsanitize=vptr` for its target. Witnessed
  in `qb-io-test-unit-constructor-names-derived`, one case a constructor, each derived class polymorphic behind a
  polymorphic first base: every case aborted before under clang 19 with the `sanitize` preset, as
  `qb-core-test-system-actor-close-after-peer` and `qb-core-test-system-actor-udp-datagrams` did, whose actors are
  clients; with no sanitizer the cases hold that the protocol keeps the complete object's address and is attached
  before the derived constructor's body.

- **A buffer the system refuses to grow ends its connection, not the process (Huly QB-1284).** A stream transport's
  `read()`, over TCP, an AF_UNIX stream or TLS, its `publish(data, size)` and `sys::file_to_pipe::read()` are `noexcept`
  and grow a pipe: with the memory refused, `std::bad_alloc` met the `noexcept` and `std::terminate()` ended every
  connection of the process, in 3.3.0 too. The read now answers `-1`, the last error `ENOMEM` (`WSAENOBUFS` on
  Windows), nothing taken off the connection: an `io<>` or an `input<>` ends with that error in
  `event::disconnected::error_code`, and one that grows in the same pass of the loop is served. `publish(data, size)`
  answers `nullptr` with the same last error, the queue as it was, as it does at the write cap. A file's read answers
  `-1`, `errno` `ENOMEM`, and closes the file. `publish(args...)` and `*this << x` throw, as before.
  An event's `push` still ends the process. Witnessed in
  `qb-io-test-system-refused-growth`.

- **A stream's `publish(data, size)` may be given octets its own output buffer holds (Huly QB-1284).** With no room after
  the last octet the buffer compacts, or moves to a larger allocation, before it queues; the copy then read the octets
  where they used to be: their old place, which the appended span overlaps, or the allocation just freed (ASan:
  `memcpy-param-overlap`, `heap-use-after-free`). In 3.3.0 too, where `pipe<char>::put()` was already safe (Huly QB-277).
  `ostream` and `stream`, over every transport, read them where they are once the room is made. With room nothing changed.
  Witnessed under AddressSanitizer in `qb-io-test-unit-stream-templates` (`StreamTemplatesOwnOutput`).

- **A QUIC session's `publish(data, size)` answers as a stream's (Huly QB-1284).** Given octets its own output holds, it
  read them where they used to be once the queue had compacted or grown; and with the memory refused it threw
  `std::bad_alloc` to its caller, in 3.3.0 too. It reads them where they are, and answers `nullptr` with the last error
  `ENOMEM` (`WSAENOBUFS` on Windows), the queue as it was and the session connected: code that caught `std::bad_alloc`
  there tests the pointer it gets. `publish(args...)` and `*this << x` throw, as before. Witnessed in
  `qb-io-test-unit-quic-protocol-statemachine` and `qb-io-test-system-refused-growth`.

- **A one-shot of `compression.h` over a `pipe<char>` may be given octets of that pipe (Huly QB-1284).** `compress()` and
  `uncompress()`, `deflate` or `gzip`, and `pipe << to_compress` / `to_uncompress`: each window of the output may move the
  pipe, and zlib read its input where it used to be, in 3.3.0 too. The input that lies in the pipe is copied first; any
  other is read where it is. Witnessed in `qb-io-test-unit-compression-codec`.

- **A pipe whose growth was refused asks for no more memory the next time (Huly QB-1284).** It doubled the size of its
  next growth before it asked for the memory: after six refusals, 20 000 octets took 2 MiB where 32 KiB hold them. A size
  no memory holds -- `reserve(static_cast<std::size_t>(-1) / 2)` -- left it unable to grow again: every later growth threw.
  Witnessed in `qb-io-test-system-refused-growth` (`RefusedPipeGrowth`).

- **`reconnect_policy::with_on_retry()` no longer writes a policy that the callback it replaces has ended (Huly
  QB-1284).** The setter assigned the callback. With Microsoft's standard library, and with libc++ (macOS), an assignment
  ends the callback it replaces and then writes the one given; a callback that held the last owner of the object a
  program keeps the policy in ended that object in between, the policy with it -- and with Microsoft's the policy's
  destructor ended the same callback a second time (MSVC 19.51: the owner's count left at a value that is not zero;
  under AddressSanitizer, with both, a heap-use-after-free write at the assignment). In 3.3.0 as well; with libstdc++
  the callback replaced ends last, and nothing was wrong. The callback is now swapped in: the one replaced leaves in the argument and ends with
  it, once the policy is no longer used. Witnessed in `qb-io-test-unit-reconnect-contract`.

- **`pipe::put(begin, end)` with iterators over the pipe's own elements no longer reads the block the pipe left
  (Huly QB-1284).** Of the two forms of `put(It, It)` -- `pipe<T>`'s and `pipe<char>`'s --, each read a range of the
  pipe itself where it is after the growth for a range of POINTERS only: a `std::span`'s iterators, with every
  library, and a `std::string_view`'s with MSVC are classes, took the element loop, and that loop read the range
  where it was before the pipe grew (AddressSanitizer: heap-use-after-free; in 3.3.0 as well). A contiguous range of
  class iterators is now put as its two pointers. A `std::vector`'s and a `std::string`'s iterators cost what they
  did: the same growths and the same element assignments as in 3.3.0. Witnessed in
  `qb-io-test-unit-pipe-allocator`.

- **A socket call by a name answers that there is no memory for it (Huly QB-1284).** `bind()`, `listen()`, `connect()` and
  `n_connect()` of a URI, over TCP, UDP and TLS, are `noexcept` and copy the URI's host or path: refused the memory, the
  program ended, in 3.3.0 too. They answer `-1`, the last error `ENOMEM` (`WSAENOBUFS` on Windows), as `connect_v4()` and
  `n_connect_v4()` do, which answered `-1` with whatever error was the last. Witnessed in
  `qb-io-test-system-socket-refused-allocation`.

- **A TLS client there is no memory to keep the server's name of is refused (Huly QB-1284).** A name longer than a string
  keeps in itself ended the program in the client's set-up, and so did `set_sni_hostname()` and `set_alpn_protocols()`, in
  3.3.0 too. The set-up is refused, OpenSSL's `malloc failure` in `tls_failure_message()`: a client is never set up without
  the name it was given. The two setters answer `false`, the setting made before kept. Witnessed in
  `qb-io-test-system-socket-refused-allocation`.

- **A datagram there is no memory for ends no program (Huly QB-1284).** `transport::udp::read()` asks its input buffer for
  the room of the largest datagram before it knows the length of the one it reads. Refused that room, it reads through the
  stack; refused the memory of the datagram itself, it drops it, counts it in `dropped_reads()` and answers
  `ErrDatagramDropped`, the last error `ENOMEM` (`WSAENOBUFS` on Windows): the object goes on. `publish_to()` answers
  `nullptr` with the same error, the queue as it was. Both are `noexcept`: the program ended, in 3.3.0 too. Witnessed in
  `qb-io-test-system-socket-refused-allocation`.

- **A certificate's serial number and addresses, and a password hashed without Argon2, are whole (Huly QB-1284).** They were
  written through a `std::ostringstream`, which keeps a refused allocation to itself: the text came out cut short as if it
  were whole, and a hash cut short refuses the right password for good. It also wrote the iterations of that hash with the
  separators of the program's locale. In 3.3.0 too. Each is now made in a string: whole, or `std::bad_alloc`. Witnessed
  in `qb-io-test-system-socket-refused-allocation` and, for the hash, `qb-io-test-unit-crypto-refused-allocation`.

- **What OpenSSL hands over is freed when an allocation is refused (Huly QB-1284).** The peer's certificate and its
  alternative names behind `get_certificate()`, `get_peer_certificate_details()`, `get_peer_certificate_chain()` and
  `tls_server_end_point()`, the names an `on_verify` callback reads, the `SSL_CTX` of `create_server_context()`, the
  parameters of `dh_params()`: each was held by a plain pointer while a string was made, and nobody freed it when that
  string was refused, in 3.3.0 too. Witnessed in `qb-io-test-unit-ssl-context-alloc`.

- **`offload`'s settings and counters end no program when the pool cannot be made (Huly QB-1284).**
  `set_offload_threads()` and `current_offload_stats()` are `noexcept` and make the pool the first time, whose queue asks
  for memory with some standard libraries. Refused, `set_offload_threads()` answers `false` and `current_offload_stats()`
  zeros; the next call makes it.

- **A failed `ssl::Context` is copied without asking for memory (Huly QB-1284).** Its copy is `noexcept` and copied the text
  of its error: refused the memory, the program ended, in 3.3.0 too. The copies share the text. A failure whose text there
  is no memory for is told as `out of memory`, and the context is not `ok()`.

- **A client that has no memory for its protocol throws (Huly QB-1284).** The constructor of a `tcp::client<>` with no
  server makes the `Protocol` its class names, and was `noexcept`: with the memory refused, `std::terminate()` ended the
  process, in 3.3.0 too. It is not `noexcept` any more and throws `std::bad_alloc`, nothing of the client left, as a
  session's, a UDP client's and a file's do. A class whose own constructor is `noexcept` still ends the process there.
  Witnessed in `qb-io-test-system-connector-alloc` (`ClientAlloc`).

### Documentation

- **A protocol's constructor keeps its component and touches nothing of it: `AProtocol` and the protocols page say
  so.** A component that names its protocol `Protocol` has it constructed by its own base class while the component is
  under construction, before the derived constructor has run -- which is why `protocol()` is set in that constructor's
  body. The rule a protocol's author follows was written nowhere: `AProtocol`'s class comment and its constructor's
  now state it, and `readme/3_qb_io/protocols.md` opens its pitfalls with it, with what to do instead (the protocol's
  own state in its constructor, the component's from the first `getMessageSize()`; a protocol whose constructor must
  use its component is installed with `switch_protocol<P>(*this, ...)` from the constructed component, never named
  `Protocol`). No code changes.

- **`qb::io::transport::udp::read()` documented `0` as "the read would block".** `0` is, as in 3.3.0, a datagram of
  no octets, whose sender still becomes the reply target; a read that would block answers a negative value, told
  apart by the system error as for any socket. The comment now says so.

- **`scripts/check-changelog.py`: every paragraph of `[Unreleased]` ends its sentence, and no headline is cut off or
  written twice (Huly QB-1221).** The release notes are written from the entries of `[Unreleased]`, and nothing read
  the section whole: an entry cut off in mid-sentence, left beside the rewrite that replaced it, passed every guard.
  The new script, run by `scripts/doc-lint.sh`, reads the section's entries and headlines as the release notes read
  them. A paragraph ends at a blank line, a heading, a table, a block quote, a line an HTML comment opens or a list
  item, so an entry cut short and followed at once by the next one is caught too; a comment closed on its line set
  aside, it must end on a stop, on a `:` before what it introduces, or on a `;` that another item of its indented
  list follows. A comment that opens a line and closes nowhere in the section, which hides the rest of the file, is a
  finding. Every entry opens on `- ` and a headline that closes every bracket and its bold where it should, no text
  stands before a section's first entry, no two headlines are the same, and there is one `[Unreleased]` heading. The
  shapes that end otherwise and are no sentence pass: a table row, a link reference definition, a thematic break, a
  fenced code block, and a line of HTML tags and of elements that hold text but no tag, or of closed comments. In every
  block a section title stands once, and in `[Unreleased]` the titles stand in one order (Huly QB-1284). With `--base`,
  the file of another commit, no entry of its `[Unreleased]` is lost: each has one of its own here, by its headline or by
  the first 120 characters of its body, or its headline stands whole in a commit message, which `--named` gives.
  `scripts/doc-lint.sh --base <commit>` asks it of the documentation workflow's own base.

- **`scripts/cite-check.py` reads two citation shapes it skipped: a range a line opens with after a citation that
  ended the line before on a comma, and a range after a label inside the backticks of its citation (Huly QB-1209,
  QB-1222).** `see src/context.h:92-111,` then `244-334, here.` on the next line, and
  `` `http.h:690-693 (Reply), 829-837` ``: the second range of each was checked by no guard. The script now checks
  both as it checks the first -- in range, not on a blank line. Each follows only a `path.ext:N` citation whose path
  opens with a letter or `_` and whose comma list is read whole, and each of its ranges stands alone; what only looks
  like one stays prose: a numbered list item after the comma (`9. item`), a time, a version, a fraction or a word
  that opens with a number (`12:30`, `3.2`, `3/4`, `64-bit`, `30_seconds`), a range after `:N` or `/N`, a label
  outside the backticks.

- **`THIRD-PARTY-NOTICES` says that the vendored stduuid and nanolog are modified, and stduuid's header marks each
  change (Huly QB-1284).** The file shipped with 3.3.0 gave neither entry a `Modified` line, while both vendored
  sources already carried qb's changes: in `src/qb/vendor/uuid/include/uuid.h`, the canonical text written whatever
  a stream's state (Huly QB-382) and the SHA-1 message length on 64 bits (Huly QB-383). Each entry now has the line
  and lists the changes; every one in `uuid.h` carries a `qb local modification` comment, and nanolog's are
  commented with their Huly issue. The notice changes no code; the one change this release makes to `uuid.h` is the
  hash, under Changed.

- **The digest members' Doxygen says what they return: raw bytes, not hex (Huly QB-1148).** `md5`, `sha1`, `sha256`
  and `sha512`, in their string and stream forms, and `evp` said "as a hexadecimal string", while each returns, as in
  3.3.0, the digest's bytes in a `std::string` -- 32 for SHA-256, not 64 characters. `to_hex_string` encodes them,
  uppercase by default.

## [3.3.0] - 2026-10-26

### Changed

- **64-bit actor identities and incarnation-aware delivery (Huly QB-970, QB-971).**
  An identity contains a 24-bit slot, an 8-bit core and a 32-bit generation. Ordinary actors and
  service tags occupy separate slot bands; logical service addresses resolve to the current instance,
  while saved instance IDs and handles never follow a replacement. A spent generation retires its slot.
  The ordinary per-core capacity is 16,711,679 live slots; identities are scoped to one engine run.
  This changes the public codec and binary layout: use `raw64()` / `from_raw()` and rebuild all
  consumers with the matching headers and libraries. The ABI fingerprint rejects mixed layouts.
  The occupied event header grows from 16 to 24 bytes; the base event and allocator bucket remain
  64 bytes. Measured on arm64 (AppleClang) and x86-64 (g++ 14), a plain byte payload fits 40 bytes
  in one bucket instead of 48 (41 to 48 bytes now take two), a `ServiceEvent` payload 30 instead of
  42 and a `CorrelatedEvent` payload 32 instead of 40; MSVC x64 measures the same for a plain
  event, while a `ServiceEvent` or `CorrelatedEvent` subclass with any payload took two buckets there
  before and still does. Derived event layouts require their own size check. `qb::Actor` stays 96
  bytes and `ActorHandle` 16. A `BroadcastId` of a core past `qb::MaxCores` is the invalid id, never
  another core's broadcast. The source exception is documented in VERSIONING.md.
  Admission retains exact reservations across user allocation, construction and init; retirement
  prevents reuse during a destructor and reacquires metadata afterwards. Ordinary free links carry
  the next complete identity. Heterogeneous subscription slots use their non-null dispatch pointer
  for occupancy, retaining full-ID comparison; the measured x64 slot size is 24 rather than 32 bytes,
  which does not imply a proportional reduction in allocated memory. Local large replies copy the
  complete bucket range before rewriting the header; remote replies fill the producer ring before
  publishing it, including across wrap, with unchanged full-ring fallback and ownership rules.
  **Performance decision (2026-10-21, Huly QB-970 / QB-900):** the maintainer accepted candidate
  T (`tableoccupancy1`), including its trade-offs against candidate C (`callbackempty1`). Windows
  x64/MSVC and WSL2 x86-64/GCC screening covered 44 configurations: six QVO shapes in three core/wait
  modes on each OS, plus four payloads on each OS. Each campaign used eight randomized common blocks,
  three identical binary copies and three repetitions per process; estimates compare medians of
  24 launch medians per arm/cell, with 95% common-block bootstrap intervals. Against contemporaneous
  develop, 30 intervals favoured T and 14 crossed zero; none was wholly adverse. This is not universal
  zero regression or equivalence, and the pointwise intervals are not multiplicity-adjusted.
  Six T/C costs had wholly adverse intervals: Windows fork-join creation 2-core park +10.12%
  [5.28, 14.35], ping-pong 1-core spin +2.77% [1.16, 3.56], Big 1-core spin +1.16% [0.15, 2.08],
  TestEvent payload +1.40% [0.49, 2.35]; WSL Big 2-core park +0.87% [0.27, 2.60] and thread-ring
  1-core spin +1.67% [1.05, 2.81]. The largest cost is against C: that creation cell is -0.24%
  [-4.52, 4.06] against develop, an uncertain result. WSL Fibonacci improved against C in all three
  modes (-5.86%, -6.10%, -6.61%); against develop the corresponding changes are -11.01%, -4.71%
  and -4.63%, all with favourable intervals. These measurements include compiled-code placement;
  no quantified residual cost has been proven inevitable for ActorId64.

- **Response resolution consumes obsolete own exchanges (Huly QB-1104).** `resolve_ask` and
  `resolve_require` return true for a live delivery or a discarded response to an operation that
  already ended. A true result no longer guarantees a continuation ran. This prevents `answer`,
  `answer_idempotent` and the usual handwritten resolver guard from replying to late replies forever.
  Registry entries stay with their actor slot across reuse and record the exact incarnation that
  last held them (the complete 64-bit identity, above), with per-slot free queues and no generation
  wrap. This fix changes neither the Event layout nor the correlation codec; retained capacity follows
  the sum of the slots' high-water demands plus permanently exhausted entries, rather than peak
  simultaneous demand alone. The unchanged 22-bit slot domain holds 4,194,304 retained entries
  per worker thread; exhausting it aborts the process, so long-lived high-fanout actor churn
  consumes this capacity even after its requests finish.

- **A VirtualCore's default affinity follows the CPUs the process was given (Huly QB-1081).** Core `i` was pinned
  to CPU `i` whatever mask the process inherited: with the calling thread narrowed to CPUs 22-23, as `taskset -c
  22,23` does (WSL2, g++ 14), cores 0, 1 and 2 ran on CPUs 0, 1 and 2, out of the operator's set, and in a container's cpuset a core numbered past it failed with
  `EINVAL` and floated; on Windows under a process mask of CPUs 22-23, `SetThreadAffinityMask(1 << 0)` was refused
  and every core ran on the whole mask. A core never given `setAffinity()` is now pinned to the CPU at its position
  in the mask its thread inherits -- on Linux the mask of the thread that calls `Main::start()` (a `taskset`, a
  cgroup cpuset, the program's own `sched_setaffinity`), which every core thread starts with; on Windows the
  process's (`start /affinity`, a job object) -- and a core past the mask's end is not pinned, so it runs on the
  whole mask. On a host that restricts nothing core `i` is still CPU `i`. An explicit `setAffinity()` keeps the CPUs
  of that mask it names and leaves the others out, with a log warning, and pins nothing when none is inside: a
  deployment's restriction is never widened by the program it restricts -- the rule a Linux cpuset already
  enforces and the one Windows enforces on a thread's mask, where a set with one CPU outside the process mask used
  to be refused whole. macOS has no mask: its defaults are unchanged (core `i` asks for tag `i`). The OS calls
  moved out of `VirtualCore.cpp` into `qb/io/cpu.cpp` (`qb::detail::inherited_cpus`, `place_thread`,
  `pin_current_thread`, beside `CPU::ThreadPinningSupported`); the macOS `pthread_setaffinity_np` shim is gone with
  them, and a refused pin's warning now names the error `pthread_setaffinity_np` returned instead of reading an
  `errno` it never set. Pinned by `qb-core-test-system-core-affinity`, every placement read back from the OS on
  the core's own thread, and by `qb-io-test-unit-cpu-topology` (every branch of the rule).
- **A server session's `close_after_deliver()` lingers: it closes after its peer, at most `linger()` -- 2 s by
  default -- once its output is delivered (Huly QB-1089).** It used to close as soon as the output was written;
  the session now stays registered meanwhile, reads and drops what the peer sends, and reports
  `on(event::disconnected)` when the peer has closed or the bound elapsed (`event::eos` still marks the
  delivery). `io::set_linger(qb::duration::zero())` restores the immediate close; `io::lingering()` tells a
  closing session from open work; `disconnect()` still aborts at once. The fix this carries is under Fixed.

- **The standalone loop drivers park in the backend instead of sleeping blind (Huly QB-1103).**
  `qb::io::async::run_until` slept 50 µs on a pass that invoked nothing, `run_sync`'s pump and `run_for`
  1 ms; on Windows a sub-millisecond sleep is served at the millisecond plus the kernel's coalescing
  (1.0–2.5 ms), so a reply that landed during the sleep was read when it ended: the pgsql
  `streaming-results` example paid 1.97 ms per `FETCH` on a 300 µs round trip (20 000 of them, 39 s,
  at the edge of its 60 s run budget), and every `run_sync`-awaited I/O resumed at least 1 ms late on
  Linux too. A pass that did nothing now parks the loop in its own backend wait through
  `listener::run_once_for()`: io readiness or a timer ends the park at poll latency, and the cap — 1 ms
  for all three — only bounds a wait that nothing ends; the cap is a heap timer, so the timerfd
  `MAX_BLOCKTIME2` case the pump used to avoid `EVRUN_ONCE` for is never computed. Measured on the
  witness (a loopback round trip, median of 2000): Windows `run_until` 1.5–2.0 ms → 26–38 µs,
  `run_sync` likewise; WSL2 g++-14 `run_until` 130 µs → the parked loop's 50–70 µs; the example 38.7 s →
  5.8–6.0 s; a `run_until` loop with nothing to do wakes ~1000 times a second on Linux instead of ~9000
  (measured on WSL2 g++-14: 15.6–17.5 % → 9.3–10.5 % of one core, the same ~10 % the 1 ms `nanosleep`
  cadence already cost `run_sync` and `run_for` there — a timer wake is accounted ~100 µs of CPU under that
  hypervisor; Windows reads 0–2 % before and after). `run_until`'s `status` is read unsynchronised and must be
  flipped on the loop thread — by a handler, a callback or a coroutine the loop runs — which every caller
  in qb, the modules and the examples already does; a flip from another thread was a data race before
  and is one now. `run_for` honours a sub-millisecond duration it used to cut to zero, and no longer
  spins a core for its whole window when a watcher is registered. Pinned by
  `qb-io-test-system-loop-drivers-park`: a reply ends the park at poll latency under `run_until` and
  `run_sync` (median under 500 µs, against ~2 ms on the Windows base), and an idle loop makes at most
  two iterations per millisecond under `run_until` and `run_for` (against ~9 under the 50 µs sleep on
  Linux, and a hot spin under `run_for`).

- **An event type aligned past `qb::EventBucket` is a compile error (Huly QB-269).** Every queue an event crosses
  -- the pipe, the mailbox ring, the activation stash -- places it on a bucket boundary and nothing stronger, and
  `qb::Event` is aligned to exactly one bucket (the cache line, 64 bytes by default). An event declared
  `alignas(128)`, or holding a member of that alignment by value, compiled at every sink and was constructed at
  an address its alignment forbids: UBSan reported `store to misaligned address ... which requires 128 byte
  alignment` at `push`, `to().push`, `Pipe::push`, `Pipe::allocated_push`, `send` and `broadcast`. The enqueue
  funnel `qb::detail::routing_safe_type_id<T>` now `static_assert`s `qb::detail::event_fits_bucket_alignment<T>`
  (`alignof(T) <= alignof(EventBucket)`) with a message naming the remedy -- keep the over-aligned data behind a
  pointer member. Code that relied on it was undefined behaviour; no event in qb, the modules, the examples or
  qb-vs-others is affected. Pinned in both polarities by `qb-core-test-unit-event-field-shadow`.

- **The embedded loop's `EVFLAG_NOSIGMASK` leaves the signal mask alone, and without it a watched
  signal is unblocked (qev, Huly QB-713).** The test was inverted, as in libev 4.33 (reversed in
  libev's CVS since): the flag unblocked a signal its caller kept blocked, and the default never
  unblocked one, against the manual. With the flag no `sigprocmask` is made, the signalfd path
  included; without it the first watcher's start unblocks its signal. qb itself never passes the
  flag and blocks no signal.

- **`socket::test_nonblocking(socket_type)` answers -1 on Windows, and `qb/io/config.h` no longer re-maps
  five C-runtime errno names (Huly QB-1003).** Winsock cannot report a socket's mode: the zero-length
  `recv()` the static form probed with blocked on a blocking socket with nothing to read, answered 0 in
  both modes with data pending, and read `WSAEWOULDBLOCK` -- the one unambiguous answer, non-blocking -- as
  "blocking". The member, which tracks the mode its own calls set, is the Windows question. On Windows the
  header still maps the socket errno names (`EWOULDBLOCK`, `ECONNREFUSED`, ...) to the WSA values the
  socket layer compares against, but `EBADF`, `EAGAIN` (mapped to `WSATRY_AGAIN`, a resolver code),
  `EFAULT`, `ENAMETOOLONG` and `ENOTEMPTY` keep the C runtime's: every translation unit that includes a
  qb socket header compared a C runtime errno with a WSA value -- `errno == EBADF` was 9 == 10009. No qb
  path compared a socket error with any of the five.
- **`qb::string`'s `operator>>` sets its target as `std::string`'s extraction does (Huly QB-1002).** A stream with
  nothing but white space left fails its sentry and leaves the target as it was -- it emptied it; past the sentry the
  target holds what was read: nothing at a white space a `noskipws` stream cannot skip, the word before a throw the
  stream's `exceptions()` asked for. The two stream operators keep their `noexcept`: 3.x keeps the signatures 3.0
  shipped (VERSIONING.md), so that throw is contained, the failure stays in the stream's state and its next operation
  throws -- removing `noexcept`, `std::string`'s behaviour, is a 4.0 change.
- **`qb::io::log::init()` says when its file cannot be opened (Huly QB-327).** It prints the one-line `WARNING` the
  load-time default prints, naming the file: every log line is discarded until a later `init()` names a file that
  opens. It was silent.
- **A log record's fields are written inline, by the logging statement itself (Huly QB-1004, after QB-366).** Owning
  the text (QB-366) had cost the producer a call into nanolog.cpp and a `memcpy` per literal field: +21 % on a record
  with four literal fields over the pointer it used to borrow. A field is now written in the caller -- a capacity
  check, the tag, the value -- so for a literal the compiler folds the length and the copy into a few stores (g++-14
  and MSVC 19.51 alike; MSVC does not fold `char_traits::find`, so a literal is measured by `strlen`, bounded by the
  array's NUL); the record's header goes straight into its stack buffer; scalars, `std::string`, `std::string_view`
  and C strings take the same inline path. The wire format and the ownership contract are unchanged. Callgrind
  (WSL2 Debian, g++-14.2, qb's release flags), instructions per record on the logging thread, before the fix / after
  it / now: four literal fields and three scalars 441 / 536 / 188; the whole `QB_LOG_INFO` of it, level check, record
  and push, 531 / 626 / 261; a `std::string` and a `std::string_view` 319 / 327 / 144. The writer thread is unchanged
  (8 282 to format the four-literal record), and so is a statement whose level is off.
- **A `qb::io::uri` with an empty port has the scheme's default (Huly QB-352).** `http://example.com:/` and
  `https://[::1]:/` now carry the default port of their scheme and the host without the colon (RFC 3986 3.2.3, 6.2.3).
  A name kept the colon -- host `example.com:`, classified `AF_INET6` for it -- and a bracketed host an empty port
  (`u_port() == 0`). An unbracketed IPv6 host ending in `:` (`fe80::`) keeps every colon in its host, as before.
- **`icase_unordered_map` / `icase_map` lookups build no folded `std::string` (Huly QB-279 follow-up).**
  `find`, `has`, `at` and `erase(key)` folded the key into a fresh `std::string` on every call -- a heap
  allocation past the small-string capacity (`"Transfer-Encoding"` is 17 bytes), and a runtime
  character loop even for a string literal. The key is now folded into a stack buffer eight bytes at a
  time (`string_to_lower::fold`) and looked up as a `std::string_view` through transparent functors: the
  maps are keyed on `qb::string_hash` (`std::hash<std::string_view>`, whose values the standard
  requires to equal `std::hash<std::string>`'s, so buckets and iteration order are unchanged) with
  `std::equal_to<>`, and `icase_map` on `std::less<>`; the vendored `ska::unordered_map` gains the
  heterogeneous `find`/`count`/`contains`/`erase` on the standard's condition (both functors
  `is_transparent`) and nothing otherwise. Only an insert still builds the folded `std::string` (the
  stored key), with the same eight-byte fold. A `const char *` key, which did not compile, is accepted.
  Measured with callgrind on qbm-http's header map (WSL2 g++-14 -O3, instructions per iteration of a
  two-`add_header` / two-`remove_header` loop, deterministic to 0.1 Ir): 1811 before the QB-279 fix,
  1913 with it (the `const std::string` key now folded, +102), 1666 with this change -- below the
  unfolded base, with every literal lookup's character loop gone as well.
- **QUIC byte-credit output follows the existing packet-drain boundary (Huly QB-503).**
  The native backend updates stream and connection offsets immediately and marks a writer attempt due;
  direct callers generate its packets, sent counters and writer-generated events through
  `drain_packets()`. The endpoint still flushes synchronously outside event dispatch, but combines
  credit updates from a dispatch batch after its handlers unwind. Sends and other mutators keep their
  synchronous drains. An interrupted credit flush retains its retry obligation for the same backend.

- **The embedded event loop is qev 5.2.0.** `qb/src/qb/ev/` stays byte-identical to the qev tag
  (`dev/agent/check-qev-identity.py`): `ev_periodic_count_addr`, the `EVFLAG_NOSIGMASK` correction
  and the loop fixes listed under qev's own 5.2.0 section ship with this release, and
  `THIRD-PARTY-NOTICES` names the fork version.

### Added

- **Snapshot adapters for autonomous listener metrics (Huly QB-154).**
  `qb::metrics::describe_dispatch` exposes watcher-dispatch timing in seconds and
  `qb_io_last_run_events` as a gauge. It neither enables timing nor reads a clock;
  deferred callbacks and coroutine resumes outside watcher dispatch are not measured.

- **`uri::has_query()` distinguishes an absent query from an explicitly empty query (Huly
  QB-169).** Parsing now retains the delimiter presence of `/path?`, while `encoded_queries()`
  remains empty. Copies and moves preserve it, and assigning new text resets it; no data member
  is added to `uri`. Mutable query-map edits continue to leave the source text unchanged.
  Under GCC, presence is recorded when the delimiter is scanned and only nonempty
  contents reach the decoding block, preserving its short path for URIs without a query.
  Other compilers retain the original finalization; both paths preserve the same URI value.

- **Per-connection QUIC RTT and listener admission controls (Huly QB-1098).**
  `backend::smoothed_rtt(connection_id)` returns an optional duration for the named native connection;
  it does not substitute the server's aggregate RTT. `set_accepting_connections(false)` lets a live native
  listener refuse new Initials with a bounded stateless CONNECTION_REFUSED response while known connection
  IDs continue normally. The refusal creates no retained connection or TLS session; packet/crypto work may
  still allocate. Both capabilities have defaults (`nullopt` / `false`), so existing custom backend source
  remains compatible and can explicitly decline support. The endpoint exposes both operations without
  creating a backend for a query. Rebuild backend implementations and consumers for the extended vtable,
  as required by the [binary compatibility policy](./VERSIONING.md#binary-compatibility).

- **`qb/io/reconnect.h`: the reconnect contract's vocabulary, shared by every client that keeps a connection
  (Huly QB-126).** Header-only, names and pure functions: `qb::io::connection_state` (`idle`, `connecting`,
  `handshaking`, `ready`, `reconnecting`, `down`), `qb::io::down_reason` (`user`, `peer`, `protocol`,
  `retries_exhausted`, `handshake_refused` -- shaped like the death watch's `qb::DownReason`), `qb::io::gap_reason`
  (`reconnect`, `overflow`) and `qb::io::gap_info` (what a gap marker carries), each enum with its count and its
  `*_name()`; and `qb::io::reconnect_policy`, the backoff of a reconnection run that `qb::redis::RetryPolicy` and
  `qb::http::RetryPolicy` now alias: `max_attempts`, `initial_delay`, `max_delay`, `multiplier`, `jitter`,
  `connect_timeout` (zero = the client's own), `on_retry`, the `with_*` builders, the pure `next_delay(attempt, rng)`
  and `allows_attempt(attempts)`. The states say where a client stands, not what becomes of work submitted outside
  `ready`: that is each client's documented policy (qbm-redis holds it, up to its command timeout; qbm-pgsql refuses
  it). Not `qb::io::async::retry_policy` (a coroutine body retried on an exception) nor
  `qb::retry_policy` (an `ask` retried). Pinned by `qb-io-test-unit-reconnect-contract`, which took over the backoff
  arithmetic cases of qbm-http's former `retry-policy` unit test.

- **`qb::metrics`: the metrics model of qb and its modules, its Prometheus text exposition, and a per-core
  registry a scrape gathers (Huly QB-154).** `<qb/core/metrics.h>` is plain values -- no actor, no clock: a
  `qb::metrics::snapshot` of families (counter, gauge, histogram) with their samples, `write_text()` in the
  Prometheus text format 0.0.4 (`# HELP`/`# TYPE` once per family, label values and help escaped, integers exact
  past 2^53, doubles in their shortest `%g` form, histograms cumulated to `le="+Inf"`, `_sum` only when the source
  keeps one), `merge()` and `canonicalize()` (one label set in any order is one series and is summed; a family
  of two types or a histogram of two bucket layouts is dropped and counted), and `describe(snapshot&, CoreStats,
  CoreId)`, the `qb_core_*` families of one core. `<qb/core/metrics_registry.h>` adds `qb::metrics::Registry`, a
  service actor per core whose actors add their counters (`add_source`, owned by a `source_handle`), and
  `qb::metrics::scrape(self, cores, timeout)`: the registry of the scraping actor's core collects its own core at
  once and asks the others, so it receives the answers and the scraping actor registers nothing; a core that does
  not answer in time is `qb_scrape_core_up{core} 0` and never fails the scrape (`qb::ask_all` throws on one silent
  target), a source that throws is dropped and counted. The counters stay plain integers of the core that owns
  them: nothing is shared, nothing atomic, nothing runs between two scrapes. The registry's service tag is a
  template parameter, so a program that never names `Registry` registers no service id. Pinned by
  `qb-core-test-unit-metrics-text` (the exposition byte for byte) and `qb-core-test-system-metrics-scrape`.

- **IO observability instruments (Huly QB-248).** `qb-io-bench-observability-overhead` supplies paired
  listener-dispatch timing and offload-pool snapshot-request workloads. Every batch verifies callbacks/results
  and cumulative-counter deltas outside timing. The offload comparison includes the full worker round trip;
  it does not disable the pool counters or claim an isolated getter latency. Tracking, dump and other observer
  surfaces remain separate workloads.

- **Core observability cost instrument (Huly QB-248).** Six benchmark cells compare
  pass timing off/on, requested CoreStats snapshots and an optional counting
  dead-letter handler. Each batch checks its work and counters outside timing.
  Startup and join are included; WARN output is filtered identically. This does
  not disable cumulative counters or claim that disabled observability is free.

- **The embedded loop exports `ev_periodic_count_addr(loop)` (qev, Huly QB-275).** `const int *`
  to the number of active `ev_periodic` watchers, read inline and valid until `ev_loop_destroy`,
  declared under `EV_PERIODIC_ENABLE` beside the other `ev_periodic_*`: the counterpart of
  `ev_timer_count_addr`, for a listener gate that must see a loop holding periodics and no timer.
  `ev_run` and every other loop function compile to the same instructions. qb's `qb-ev` archive
  exports 73 `ev_*` on Linux and 74 on Windows (`ev_default_loop_ptr` included).
- **`merge()` on `qb::unordered_set`, `qb::unordered_flat_map` and `qb::unordered_flat_set` (Huly QB-1004).** The node
  set relinks its nodes as the node map does; the flat tables move each element whose key is absent (a flat table
  relocates its elements, so no pointer into one survives an insertion anyway). A set merges from a set of its own
  element type, as `std::unordered_set::merge` does. Pinned by
  `UnorderedMapContract.TheFlatMapMergesAsTheNodeMapDoes` and `UnorderedMapContract.TheNodeSetMergesByRelinkingToo`.
- **`nanolog::log_file_opened()` and `NanoLogLine::operator<<(string_literal_t)` (Huly QB-327, QB-366).** The first
  says whether the last `nanolog::initialize()` opened its file; the second borrows static text explicitly -- the
  pointer a char array is no longer stored as.
- **`icase_basic_map::lookup_fold_capacity` names the longest key a lookup folds on the stack (Huly QB-1068).**
  `find`, `has`, `at` and `erase(key)` build no `std::string` for a key of up to that many bytes (128; 0 for a
  map that converts every key) and allocate for a longer one. A caller that must not allocate -- qbm-http's
  `noexcept` header lookups -- takes another path past it.
- **`Actor::push_reply(event)` and `Actor::push_forward(dest, event)`: the push-family answers (Huly QB-976).**
  `reply()` and `forward()` are eager: across cores `VirtualCore::send(Event const&)` publishes the answer straight
  into the peer's mailbox, ahead of whatever the handler pushed to that peer earlier -- the documented `send`-family,
  unordered contract, and the property a peer waiting on nothing else is served by. The two new spellings reuse the
  received event exactly as their siblings (`dest`/`source` swapped, or `dest` replaced with `source` kept; the
  non-const `on(E&)`; consumed after the call; a broadcast refused) and take the pipe instead, so the answer keeps
  its place behind everything the actor `push`ed to the same destination and travels with them at the end of the
  pass -- the FIFO `push` promises, same core and cross-core alike. Nothing on the existing paths changes; the
  ordered answer costs the pipe copy a `push` costs. The alternative -- ordering `reply()` itself behind the pipe's
  pending events for the same destination -- was prototyped and measured (WSL2 g++-14, 3 physical copies a side,
  seeded order, A/A): every hub shape paid the per-answer filter (savina/chameneos +8.8/+9.6 %, big +5.8/+7.1 %,
  the two-core ping-pong +1.9 %) for a contract no shipped program needs. So `reply()` / `forward()` stay the
  immediate, unordered answer, and `push_reply()` / `push_forward()` are the FIFO one -- the verb names the family,
  as `push<E>` against `send<E>`. Pinned by `PushReply.*` and `ReplyIsImmediate.*` in
  `tests/core/system/messaging/messaging-reply-forward.cpp`.
- **`CoroutineScheduler::recycle()` and `listener::recycle_coro_scheduler()`.** Return the scheduler to a
  freshly constructed state -- every tracked frame destroyed, as `reset_coro_scheduler()` does -- while keeping
  the scheduler bound and its storage allocated. A `VirtualCore` uses it at teardown so the next engine on the
  same thread starts warm; when nothing is owned or parked it costs a few loads.
- **`io<>` helpers and checks for a client that is ITSELF the io of every connection it opens (Huly QB-202).**
  `reset_for_reconnect()` clears both buffers and the protocols before the next transport is installed --
  `dispose()` and `start()` never touched the buffers, so what the previous connection left in `out()` was the
  first thing the next one sent. `disconnect_now()` (standalone clients) completes the teardown before it returns,
  without a loop pass -- or, from inside a protocol handler, as soon as that handler returns -- so a `connect()`
  issued right after cannot overtake it. Both are protected, like `reset_io_state()`. `start()` and
  `reset_io_state()` now assert in debug that no `disconnect()` is pending, and `start()` that it is not called
  from inside `dispose()`: each cancelled the teardown in silence.
- **`scripts/check-handler-access.py`: an optional-event handler its gate cannot see is refused (Huly QB-252).**
  The framework dispatches `disconnected`, `eos`, `pending_read`, `dispose`, ... only when `qb::has_on`,
  `has_method_on` or `qb::has_own_on` sees the handler, and two shapes hide it with no diagnostic: a private or
  protected `on(Evt)` whose class does not befriend `has_method_on` (befriending the dispatching base is not
  enough), and an `on(Evt&)` where the gate probes an rvalue. The gated events are derived from the framework's own
  gates; it runs in the format-check lane over qb, and over the modules and the examples from the superproject.
- **`Actor::getCoreStats()`: what a core has done since it started (Huly QB-162, QB-50).** A copy of a new
  `qb::CoreStats` (`<qb/core/CoreStats.h>`, through `<qb/actor.h>`): loop passes, events received, events published
  into another core's mailbox (with their size in buckets), publish attempts that met a full mailbox
  (`sends_blocked`, the backpressure signal), `EventQOS0` events dropped on backpressure, qb-io callbacks run. Every
  count is cumulative and monotonic; the snapshot is of the caller's own core, and a view across cores is asked for
  (`qb::ask_all`), never read. The counters are the ones the idle policy already kept: they accumulate now instead of
  being cleared at the end of every pass, and the io count is the loop's own, read instead of stored after every io
  pump -- so the pass stores less than it did, and the one addition to the event path is the count of a direct
  cross-core `send` / `reply` / `forward`. Two of those counts
  said something false: a direct cross-core send was counted nowhere -- every reply of a two-core ping-pong -- and an
  `EventQOS0` dropped on a full mailbox was counted as sent. The idle policy decides exactly as before. Pinned by
  `tests/core/system/engine/core-stats.cpp`, conservations exact; it is also the first system test of the QoS-0 drop.
- **Dead letters: every event that reaches no actor is counted, logged and reported with its reason (Huly QB-163,
  QB-52).** `qb::DeadLetter` (`<qb/core/DeadLetter.h>`): type id, source, destination, core and a
  `qb::DeadLetterReason` -- `not_found`, `unhandled`, `stash_overflow`, `init_failed`, `oversize`, `peer_stopped` --
  never the event. `CoreInitializer::setDeadLetterHandler()` installs a per-core `std::function` the core calls on
  its own thread (a throw from it is contained and logged), and `CoreStats` gains `dead_letters` and
  `dead_letters_by_reason`. Until 3.3 the engine logged ONE of these shapes -- a unicast whose type no actor of the
  core had registered -- and dropped the others in silence: a unicast to a dead or unknown id whose type some actor
  of the core handles (the common shape of a stale id), a default event to an unknown id, the stash of a failed
  asynchronous `onInit()`, the residue for a stopped core. The router reports from the branch that already dropped a
  unicast with no handler, through a static hook of `qb::Event` found by a concept and called out of line -- a router
  over any other event type compiles as before -- and the reason is decided in the cold path. One window stays
  unreported, by measurement: an event of a type the actor handles, reaching it after it was killed earlier in the
  same pass and before its reap, is skipped by the dispatch trampoline every event runs through, and a report there
  moved GCC's inlining of the handler (+4 % on the one-core pass probe); once the actor is reaped, the same id is
  `not_found`. The delivered path pays nothing for the reports, measured on both hosts (MSVC 19.51, g++-14): the
  Savina one- and two-core cells and the pass, ask and push probes are level with the tree before -- once MSVC was
  told the not-found branch is `[[unlikely]]` (it had laid the report between the handler call and the epilogue) and
  `__stash_event__` was kept out of line (shrunk, it began to inline into the receive loop and spill its index).
  Pinned by `tests/core/system/engine/dead-letters.cpp`, the oversize probe and the activation-gate disposal test.
- **Pass timing: how long a core's passes take, the park excluded, on a core that asks (Huly QB-165).**
  `CoreInitializer::setPassTiming()` fills `CoreStats::pass_time`, a new `qb::TimingStats` (`<qb/system/time.h>`):
  count, total, last, max, and `recent_max` -- the longest pass of the last one to two seconds, the gauge a handler
  that blocks its core shows in, for a second or two after it happened. A timed core reads the monotonic clock twice
  a pass; an untimed one -- every core's default -- reads no extra clock: `__workflow__` picks one of two
  instantiations of the loop at thread start, and the untimed one was measured level with the loop before it on both
  hosts. A bare listener times its watcher dispatch instead: `listener::set_dispatch_timing()` swaps libev's
  `ev_invoke_pending` for one that reads the clock around it, `dispatch_timing()` reports it; off, libev's own
  dispatch runs through the same pointer. Pinned by `tests/core/system/engine/pass-timing.cpp`,
  `tests/io/unit/async/listener-dispatch-timing.cpp` and the recorder's cases in `tests/core/unit/system/time.cpp`.
- **Death watch: `Actor::watch()` / `unwatch()` and `qb::DownEvent` -- learn that another actor is gone, whatever ended
  it (Huly QB-51).** `watch(id)`, from any actor, of an actor on any core, is answered by exactly one
  `qb::DownEvent{watched, reason}` (`<qb/core/DeathWatch.h>`, through `<qb/actor.h>`): after the watched actor's
  destructor ran -- `killed`, `init_failed` (its `onInit()` returned false or missed its activation deadline),
  `init_threw` -- at once with `unknown` for an id no actor holds, and `core_stopped` when its core had stopped or
  ended on an exception. `unwatch(id)` closes the watch: no `DownEvent` of it arrives afterwards, not even one already
  on its way. Until 3.3 an actor learned of a death only if the dying one said so, or from a health check's timeout.
  A watch is a record on the watcher's core, closed once by its one answer, by `unwatch()` or by the watcher's
  removal; every answer carries the watch's ticket and becomes the `DownEvent` only where it closes that record, so
  two answers deliver one and an answer about an id's previous holder never closes a later watch of the reused id. A
  request travels to the target's CORE, not to the actor, so an actor still in its `onInit()` cannot stash it and
  lose it with a failed init. A core that stops tells the cores still running that watched one of its actors (each
  watcher core sets its bit in the watched core's set, Huly QB-203), as the last thing its thread does -- after it
  was marked stopped and destroyed with its actors, on a normal stop, a failed start or an exception -- and a
  store-load fence on each side guarantees that a watch reaching it too late is
  answered (`core_stopped`) by the watcher's own core. The death watch's own events are never dead letters. Nobody
  pays for it who does not use it: no pass reads anything, and removing an actor tests two empty tables -- measured
  level on both hosts (MSVC 19.51, g++-14): the Savina one- and two-core cells, `fib` among them (it creates and
  destroys 57 312 actors a repetition), and the pass, ask and push probes; the two cells that read +1..2 % on one
  host were placement -- a code-layout lottery on MSVC (`fib`, family medians +0.6 / +0.9 % against layout variants
  of the control spanning 4 %) and both sides built at 64-byte alignment on g++ (pass-cost +0.08 %). Pinned by
  `tests/core/system/engine/death-watch.cpp` (20 cases, a 200-round race against a core's stop among them), which
  catches each of six defects planted one at a time.
- **`qb::Supervisor` watch mode: `qb::supervision::watch` restarts a child gone for any reason (Huly QB-51).** The
  constructor's new last argument (`qb::supervision::cooperative` by default, the 3.2 contract) makes the supervisor
  watch every child it spawns: a child killed by someone else, or whose `onInit()` failed, is restarted by its
  `DownEvent`, and one whose `onInit()` fails synchronously -- `spawn_child` returns an invalid id -- on the next
  pass. A child that calls `stop()` is still restarted once: the supervisor unwatches a child before it replaces it,
  so the death of the outgoing child is never taken for its replacement's, which most likely reuses its id -- a
  double restart, and an orphaned child, that the three strategies' watch-mode tests count, and catch when the
  unwatch is taken out.
- **`co_await qb::io::async::offload(fn, args...)`: a call that blocks runs on a pool, and the coroutine resumes on its
  own loop (Huly QB-69).** A blocking file read, a `getaddrinfo`, a KDF sized for a login endpoint, the compression of
  megabytes: on a qb-io loop each held the thread -- under qb-core, every actor of the core -- and the book's remedy was
  a thread of your own and an event back. `offload` (`<qb/io/async/coroutine/offload.h>`, through `<qb/io/async.h>`)
  copies the callable and its arguments at the call, runs it on a process-wide pool, destroys it there, and hands the
  result -- a value, never a reference -- back by `co_await` on the thread that awaited, rethrowing what the call threw.
  The pool is qb-io's first worker threads, confined: none exists before the first `offload`, two by default
  (`set_offload_threads(n)` before that), FIFO; `current_offload_stats()` reads its counters. A running call is never
  interrupted: a frame destroyed while it runs is not resumed, its result is destroyed on its loop and counted
  `discarded`. Inside an actor, `ScopedCoroContext::offload` is the form: a kill ends the wait at once with
  `cancelled_error` (a bare `offload`, like a bare `sleep`, waits through a kill). Each awaiting thread gets a
  completion port, its own `ev_async` on its loop, started while an offload of the thread is in flight: the loop counts
  as busy then, so a `VirtualCore` parks inside it and the pool's send ends the park, and the send is made under the
  port's mutex, which keeps it off a loop being destroyed. No existing path changed to make room for it -- `has_work()`,
  the non-blocking pass's gate and the park already treat a referenced `ev_async` and a cross-thread send as work.
  Nobody pays for it who does not call it: no instruction of the hot path changed -- the linked qb-vs-others binaries
  compared function by function on g++-14 (the core, the loop, the mailbox and the scheduler only moved, by multiples of
  64 bytes) and every recompiled function on MSVC 19.51 (18 898 identical, 298 new) -- and the Savina cells and the
  pass, ask and push probes measured level on both hosts (`fib` one-core +1.4 % on g++ was placement: -0.3 % with both
  sides built at 64-byte alignment). A round trip costs 1.7 µs on a polling MSVC loop and 12.4 µs on a parked one, 13.3
  and 26.8 µs on WSL2, where a pool thread's wake from its condition variable is the cost; a burst through the two
  threads, 0.48 and 1.07 µs an offload (`tests/io/benchmark/coroutine/offload-roundtrip.cpp`). Pinned by
  `tests/io/system/coroutine/offload.cpp` (eight cases, on the per-backend matrix), `offload-pool.cpp` (the pool's lazy
  start and sizing, alone in its binary: ctest shuffles a binary's cases, and the pool starts once per process),
  `tests/core/system/coroutine/coroutine-offload.cpp` and a case of `core-park-wake.cpp`, which catch each of eleven
  defects planted one at a time; `examples/03-coroutines/15-offloading-blocking-work.cpp` measures a 5 ms heartbeat
  beside a 300 ms call: inline, its worst gap is the call; offloaded, one tick.
- **Connect over a list of addresses (Huly QB-164).** `qb::io::async::tcp::connect(std::vector<endpoint>, host, func,
  timeout, verify_peer)` -- also with an existing socket (one built from an `ssl::Context` keeps its policy) and as a
  coroutine, `co_await tcp::connect<Transport>(endpoints, host, timeout)` -- and the blocking
  `tcp::socket::connect(endpoints[, timeout])` / `ssl::socket::connect(endpoints, hostname[, timeout])` connect to the
  first address that answers, with the fallback below; `host` is TLS's SNI and verification name. The form for addresses
  resolved off the loop: `co_await offload(...)` around `qb::io::socket::resolve_v4`, then connect. With them,
  `qb::io::tcp::resolve_endpoints` and `qb::io::tcp::connect_attempt_budget`.
- **A certificate renewed without a restart: `tcp::ssl::listener::reload_context(Context)` (Huly QB-205).** The
  connections accepted after the call present the new context -- a renewed certificate, with whatever ALPN,
  verification and ciphers it carries -- and every connection accepted before keeps the one it was minted from,
  established or with its handshake still to run: an `SSL` holds a reference on its `SSL_CTX`, so nothing is
  dropped. A context that is not `ok()` -- missing files, a certificate and a key that do not match -- is refused
  with `false` and the listener goes on serving the certificate it had; `init(Context)` stays the setup call,
  installing what it is given. It runs on the thread that accepts; loading the files can run on the offload pool.
  The raw setters' configuration of the previous context does not carry over, and a session resumed after the
  reload gets a full handshake. Pinned by `tests/io/system/tls/tls-context-reload.cpp` (two certificates generated
  in memory, every handshake pumped from one thread so "accepted before, handshaken after" is an order, not a
  race), which catches a reload that changes nothing and one that installs a falsy context; a reload that rewrites
  the served context in place is caught only by its identity check, since OpenSSL copies the certificate into each
  `SSL` at accept -- its harm is the race with the other holders of the context, which no single-thread test shows.
- **The zstd and brotli codecs, opt-in (Huly QB-79).** `QB_WITH_ZSTD` / `QB_WITH_BROTLI` (OFF by default, both need
  `QB_WITH_COMPRESSION`) register `algorithm::ZSTD` (`"zstd"`) and `algorithm::BROTLI` (`"br"`) in
  `qb::compression::builtin`, in both directions and AFTER gzip and deflate, so a server that takes the first registered
  codec when the client leaves the choice still takes gzip; `make_zstd_compressor(level)` and
  `make_brotli_compressor(quality, window_bits)` build tuned compressors. Resolution is system-only (`FindZstd.cmake`,
  `FindBrotli.cmake`, installed with qb so `find_package(qb)` recreates `Zstd::Zstd` / `Brotli::Encoder` /
  `Brotli::Decoder`); a codec asked for without its library is a configure error. The superproject's presets and qb's CI
  lanes turn both on (`libzstd-dev libbrotli-dev`, `brew install zstd brotli`, vcpkg `zstd brotli`); qb's own presets
  do not. New test tokens `REQUIRES zstd` / `brotli`. One provider contract (`codec_contract.h`) holds every codec --
  `compression-zstd`, `compression-brotli`, and gzip and deflate in `compression-codec`: any input piece and output
  window, a truncated stream never done, a corrupt one refused, `reset()` reusable. It catches four defects planted one
  at a time in the providers: zstd reporting `done` early when compressing and when decompressing, brotli fed new input
  while a flush still drains (which brotli refuses), and the zlib early return under Fixed. On Windows a brotli body
  given whole in its first call is encoded with the narrowest window that holds it (Huly QB-93): there the wide
  window's hasher is allocated on fresh pages at every stream, and a 4 KiB body compressed in 38 us instead of 268, a
  64 KiB one 20 % faster, at the same ratio; on glibc the wide hasher is the faster one (4 KiB in 30 us against 33), so
  the window stays as configured -- `compression-brotli` checks the window each platform writes. The `compress-codecs`
  bench's `Codec` cases measure every registered codec on JSON and HTML, a provider per stream as a server makes one
  per response; that is what ordered qbm-http's preference lists.
- **One listener per core on one port: `tcp::listen_options{.reuse_port = true}` (Huly QB-78).** Every `listen`
  overload takes it (a defaulted last parameter), and `socket::reuse_port(bool)` is its low-level twin; both set
  `SO_REUSEPORT` before the bind. On Linux the kernel balances the accept across the listeners sharing the port --
  one per `VirtualCore`, each accepting and serving its own connections with no hand-off; macOS and the BSDs share
  the bind without balancing; Windows has no such option and a listen that asks for it fails with `ENOPROTOOPT`,
  its socket closed, instead of binding a port no one else may take. Pinned by
  `tests/io/system/tcp/listen-reuse-port.cpp` (two listeners share a port only when both asked; on Linux 64
  connections over two listeners land on both), which catches six defects planted one at a time across Windows
  and Linux; `examples/05-services/05-sharded-accept` measures the distribution over four cores.
- **OCSP stapling, typed on `qb::io::ssl::Context` (Huly QB-83).** `on_ocsp_staple(fn(servername) -> DER)` staples
  the response a server returns (an empty vector staples none); `on_ocsp_response(fn(OcspContext&) -> bool)` makes
  every connection of a client context ask for a staple and judges it -- `false` fails the handshake -- through a
  view holding the DER response (empty when none was stapled), the SNI name and the `SSL` for OpenSSL's `OCSP_*`
  checks. The `Context` claimed typed callbacks replace OpenSSL's raw C pointers, yet OCSP existed only as
  `int(*)(SSL*, void*)` plus a `void*`. The raw setters stay, as escape hatches; each typed callback shares its
  OpenSSL slot with the raw setter of the same job (both OCSP roles share one), so on one context the last set
  wins -- now said on both sides. Pinned by `tests/io/system/tls/tls-ocsp-callbacks.cpp` on a generated CA and
  leaf with a real GOOD response that the client check verifies: OpenSSL 3.6 parses staples on both ends and
  staples nothing for a self-signed certificate, so no stand-in bytes. The single-thread TLS harness it shares
  with `tls-context-reload.cpp` moved to `tests/io/shared/tls_pump.h`.

- **`CoroutineScheduler::dump()`: the coroutines parked on a thread, by name, with what each waits on and for how
  long (Huly QB-71).** `CoroutineScheduler::spawn(name, task)` / `spawn(name, callable)` and `Actor::spawn(name, fn)` /
  `spawn_detached(name, fn)` give a coroutine a name for as long as its frame lives -- held in the thread's tracking
  table and erased by the frame's promise destructor, through the one test it makes anyway; a program that names
  nothing pays nothing for names, and while a named coroutine lives every frame destruction on its thread pays one
  hash lookup. The unnamed Actor forms are the named ones with an empty name. `set_suspension_tracking(true)` turns
  on, for the calling thread, the recording of every suspension on an awaiter of qb or of its modules: what it waits on (`"sleep"`, `"io"`, `"ask"`, `"mutex"`,
  `"channel recv"`, `"task"`, `"pgsql"`, ...), when (the CPU counter, calibrated against the monotonic clock), and,
  for a coroutine awaiting a task or a generator, its frame. `dump()` returns a `std::vector<parked_coroutine>` -- the
  recorded suspensions, the coroutines parked on a loop watcher, the roots, longest waits first -- and
  `dump(std::ostream&)` writes one chain per root, from the root down to the awaiter actually parked. Off -- the
  default -- a suspension costs one load of a process-wide count of the threads that track and one branch, a frame
  destruction the same on a second count, the threads that track or hold a name: no thread-local access, no clock
  read, no allocation, nothing in the frame -- and a name, tracking off, never taxes a suspension; measured against 3.2.1's develop on both hosts (3 copies a side, random order, 8 rounds): WSL2 g++-14 level on every coroutine and ask cell; MSVC 19.51 level or faster except the async mutex +3.1 % and semaphore +3.7 % micro cells -- the three instructions of the off test on a 16-cycle operation, measured in /FAs -- with the task promise destructors forced inline there (`QB_MSVC_FORCEINLINE`, `qb/utility/branch_hints.h`) because the hook had made MSVC stop inlining them. The
  record is written by the awaiter, first thing in `await_suspend` -- the two that transfer to another coroutine, a
  task's and a generator's, last and without a call: they hand the suspension to a per-thread recorder coroutine, so
  their fast path stays a leaf on MSVC, which does not shrink-wrap -- rather than by a `promise_type::await_transform`, which would have labelled user awaitables too but kept 8 bytes of frame per await
  site and cost the async mutex up to 3.6 %, measured. An awaitable of your own labels itself with the public
  `qb::io::async::track_suspension(h, "kind")`; one that does not leaves its coroutine with the record of its previous
  wait. `scripts/check-awaiter-tracking.py` holds every awaiter of qb to the rule in the format-check lane, and those
  of the modules from the superproject. Pinned by `tests/io/system/coroutine/suspension-tracking.cpp` and
  `tests/core/system/coroutine/coroutine-dump.cpp`; each guarantee was proven by a mutation that makes its case fail
  (30 mutations across qb and the three modules, 30 proven).
- **`qb::CircuitBreaker::trial()` and `on_abandoned(now_ns, trial)`: a release names the trial it gives back (Huly
  QB-297).** `allow()` numbers every open -> half-open admission; `trial()` reads the number (0 before the first),
  and `on_abandoned(now_ns, trial)` releases that trial only if it is still the one in flight -- a no-op for `0`, the
  number a call admitted while closed holds, and for a trial already verdicted and superseded. It is the form for a
  caller that may not hold the trial in flight; `qb::ask_guarded` uses it. The number sits in the padding after the
  threshold: `sizeof(CircuitBreaker)` is unchanged on x86-64 and arm64.
- **`qb::Supervisor::restarts_in_window()`: how close a supervisor is to escalating (Huly QB-299).** The restarts its
  sliding-window cap still counts, the number compared with `max_restarts`: once it reaches the cap, the next child
  failure escalates instead of restarting. It reads 0 with no window, and 0 with no cap, where no restart history is
  kept any more (under Fixed). `restarts()` stays the cumulative count.

- **`tcp::ssl::socket::handshake_wants_write()` and `qb::io::ssl::set_alpn_protos_server()` (Huly QB-301, QB-308).**
  The first says which readiness a pending handshake waits on -- after a `handshake_status()` of 0, `true` when
  OpenSSL's output did not fit the socket, `false` when it waits for the peer's bytes -- from the state OpenSSL keeps
  (`SSL_want_write`), with no I/O and no new member. The second is the raw sibling of `set_alpn_protos_client`: a
  server `SSL_CTX`'s ALPN accept-list, most preferred first, kept on the context where `Context::alpn()` keeps it.
  Both serve the fixes below.
- **`qb::allocator::region_cache` and `region_allocator<T>` (`qb/system/allocator/region.h`, Huly QB-1012).** A
  process-wide cache of page-granular regions mapped by the platform (`mmap`, `VirtualAlloc`), the home of the
  engine's per-core buffers that grow with it (under Fixed). Its one public operation, `region_cache::trim()`, unmaps
  every cached region -- never a lent one -- for a process that lives on after its engines and wants its footprint
  back; nothing in qb calls it. `region_allocator<T>` is the stateless standard allocator over it: a request of at
  least 64 KiB is a region, a smaller one the global allocator's; `region_vector<T>` and `region_ptr<T>` (built by
  `make_region<T>()`) are its two shapes. The cache's acquire and release, its growth helpers and its counters are
  `detail`. Cold path only: a container reaches it when it grows or dies, never per event. A lookup -- an exact size,
  the largest within a range -- bisects a table of the sizes cached, so its cost under the lock does not grow with the
  number of regions held: on Windows the runtime-producer `mpsc::ringbuffer` keeps a region per ring there (Huly
  QB-203), 4 032 for 64 buffers of 64 producers that all wrote, which a lookup walking the cached regions visited one
  by one, a page each. A region can also be RESERVED (`detail::region_acquire_reserved`, Huly QB-203): on Windows a
  range `VirtualAlloc(MEM_RESERVE)` holds for its owner, who commits its pages as it needs them
  (`detail::region_commit`), cached with what was committed in it and apart from the committed regions of its size --
  neither kind is ever lent for the other; on POSIX, where a mapping's pages are the process's once written, it is a
  region like any other. The engine's mailbox blocks are reserved regions (under Fixed). Pinned by
  `qb-io-test-unit-region-cache`.
- **`qb::lockfree::mpsc::block_ringbuffer<T, max_size, Closed>`: an MPSC ring buffer whose every producer ring its
  constructor builds, in one block -- the engine's mailbox (`qb/system/lockfree/mpsc.h`, Huly QB-203).** The
  runtime-producer `ringbuffer<T, max_size, 0>`'s forms -- `enqueue_at<Index>`, `enqueue(index, ...)`, the round-robin
  `enqueue(...)` under a producer's lock, `dequeue`, `has_data`, both `consume_all`, `ringOf` -- over one block of
  `nb_producer` rings at their natural stride, each constructed by default-initialisation: its lock and index lines
  written, its slot array left to its producer's writes. Its walks read a ring where the block holds it, as the vector
  of rings did -- no slot loaded, no test. `rings()` is its producer count, `closed()` says whether its rings are
  built closed, `block()` and `block_bytes()` where they are. On POSIX the block is a `region_cache` region and its
  rings are `spsc::ringbuffer`, the fixed ring's code to the instruction. On Windows it is a reserved region and its
  rings are built CLOSED (`Closed`, true there by default) -- full to their producer, empty to their consumer: the
  constructor commits each ring's header pages, and the producer's first write commits the ring's slots and opens it,
  on the slow path a producer takes when its snapshot of the consumer's index cannot prove room, so a write that fits
  tests nothing new; a refused commit terminates, the send path being `noexcept`. Only a closed block's rings carry
  the test of the closed mark, so a POSIX engine compiles none of the protocol; `block_ringbuffer<T, N, true>` builds
  closed rings on POSIX too, where they commit nothing, to run the protocol under ThreadSanitizer. A ring has one
  producer by construction -- one thread per index -- so two threads never race its first write, and the round-robin
  forms open a ring under its producer's lock. Pinned by `qb-core-test-unit-mpsc-block-ring`.
- **A spinning core's idle poll is paced by one ordered read of the CPU counter, the same instructions on both
  compilers (Huly QB-251); the pass holds less live state, and the tick phase and the reap run out of its loop (Huly
  QB-257).** An idle pass of a spinning core is a poll of its peer rings, and what sits between two polls decides the
  cross-core exchange: 3.2's loop-clock pass measured the 2c-spin cells +25 % with no serialized work there, and the
  pacing it kept was the park policy's clock read -- `lfence; rdtsc` under the Linux vDSO, a `QueryPerformanceCounter`
  call on Windows, ordered as the kernel chooses -- plus whatever the pass happened to do, so an unrelated change that
  made the pass one load lighter moved the Windows 2c-spin cells +2.5-3 % (QB-65). An idle pass now makes one ordered
  counter read -- `lfence; rdtsc` on x86-64 under MSVC, clang-cl, g++ and clang alike, `isb; mrs cntvct_el0` on arm64,
  an internal helper of `<qb/system/time.h>` -- with an explicit floor between two of them, `kIdlePollFloorNs` in
  `VirtualCore.cpp`, a constant 0 (one read, the value measured); the idle stamp and the idle-spin floor are kept in
  the counter's ticks, converted once from the listener's calibration, so an idle pass reads no clock until it parks
  (the clock then caps the park by a pending request deadline; the deadline list keeps its coarse pre-check on every
  pass, the idle pass no longer hands it a precise reading). Inside the loop: a pass judges idleness by what its
  phases returned -- the io turn's count, the flush's and the receive's result -- instead of summing three cumulative
  counters and keeping the previous sum live across the loop; the `qb::ICallback` tick phase and the reap are
  out-of-line members, so a core without callbacks carries none of their code, stack slots or thread-local guard in
  its loop body; `listener::run()` writes its two counters once per turn and its pending-count test is branchless; the
  mailbox's copy-out `consume_all` tests each ring's published index inline before the per-ring dequeue call. On MSVC
  the pass's signal generation now stays in a register (it was reloaded from the stack at every back edge) and the
  loop body lost 84 of its 306 instructions. `CoreStats` and every documented behaviour of the park policy are
  unchanged. Measured -- on this change with a since-dropped prototype compiled in and switched off -- against develop
  before it, same quiet session, 3 physical copies a side, 4 seeded rounds: on WSL2 / g++-14, savina ping-pong 1c
  -2.5 %, thread-ring 1c -5.0 %, ping-pong 2c -4.0 % spin / -4.5 % park, fork-join 2c -1.9 / -1.6 %, the pass-cost
  probe -2.8 %, ask -2.1 %, the cross-core send hop -12.1 %, dev/bench's multi-core ping-pong latency -6.3 % and
  one-core pipeline -4.8 %; on Windows / MSVC, ping-pong 1c -6.9 %, thread-ring 1c -1.7 %, fork-join 2c park -3.4 %,
  pass-cost -4.5 %, ask -7.6 %, the cross-core hop -15.0 % send / -12.8 % push, the 2c cells within their copy spread.
  The residual, not paid back: on WSL2, savina thread-ring 2c reads +6.1 % spin / +7.0 % park -- a phase-locked cell
  whose fast regime the control drew in 75-94 % of 16 launches and this change in 6 %, the same attractor every change
  to the loop's shape loses, and the jittered cross-core push probe sits +2.7 % inside the control's range; and
  dev/bench's `BM_PINGPONG` 8c reads +9.0 % (the gate's threshold for it is 10.7 %), its ungated 1c case +5.7 % (the
  case's spread is 12.4 %). Making the idle poll's phase de-correlated, judged by mode share, is a follow-up.
- **`qb::lockfree::mpsc::ringbuffer<T, max_size, 0>` constructs a producer's ring on that producer's first enqueue,
  and says how many it holds (Huly QB-203).** The runtime-producer form value-initialised a `std::vector` of all its
  producers' rings at construction -- every byte of every slot array written, used or not. It now holds one slot per
  producer (eight to a 64-byte line, in whole lines) and constructs a ring when its producer first enqueues, by any
  producing form or `ringOf(index)`: default-initialised, so the slot array's pages become the process's only as the
  producer writes them, and published by a release store its readers load with acquire, after a compare-exchange that
  claims the slot so that two threads never construct one ring. Where a ring lives is the platform's. On POSIX it is
  built in its place in one block the buffer takes at construction from `region_allocator` -- from 64 KiB a
  `region_cache` region (Huly QB-1012) whose pages no ring was written into are not the process's, and whose last
  bytes hold the slots, so a buffer holds nothing on the heap but its own object. On Windows it is a region of its
  own, allocated by that first enqueue: a committed mapping would commit every page of a block. Either way a destroyed
  buffer's regions stay mapped for the next of their size until `region_cache::trim()`. A ring starts at its own
  offset in its pages, in the bytes the page rounding leaves (28 slots of 128 bytes for engine-sized rings, five
  further per producer and one per step of the buffer's colour): page-aligned rings would put every ring's index lines
  in one L1 set and one 4K-aliasing class, the hazard `segmented_pipe` staggers its segments against, where the
  vector's 66 176-byte stride spread them -- the stride the block keeps. Construction and the consumer's walks
  (`has_data`, both `consume_all`, `dequeue`) construct nothing; a walk reads one slot per producer and skips an empty
  one, where an unused ring cost the two lines of its header. The engine's mailbox is no longer this type but
  `block_ringbuffer` (under Added): its producers all produce, and a consumer that skips empty slots polls its live
  rings harder -- with the engine's rings constructed by their first events, a chain of eight cores passing one event
  ran 46 to 47 loop passes per round trip against 35 to 36, and took 9 % longer per round trip. On Windows the first
  enqueue on an index can throw `std::bad_alloc` and no later one can; on POSIX none can, the constructor having taken
  the block. `rings()` (runtime form only) counts the rings constructed so far. The fixed-producer form is unchanged.
  Pinned by `qb-core-test-unit-mpsc-ring-allocation`.
- **`ActorId::is_valid()` tests the service id alone: `(0, core)` is invalid on every core (Huly QB-1007).** It
  tested the whole 32-bit value, so `(0, c)` read valid on every core but 0, although no actor ever holds service
  id 0 -- it was the id a service got when its `ServiceIndex` was read too early (under Fixed). `NotFound` stays
  invalid and a `BroadcastId` valid; an id built with service id 0 for a non-zero core now tests invalid.
- **A service tag whose first registration comes while a `VirtualCore` is alive is refused (Huly QB-1007).** Every
  tag a program names registers at static initialisation, and each core seeds its pool of ordinary-actor ids above
  the registered tags; a tag registering later -- one an image loaded mid-run brings -- took the next id, the first
  one every live core's pool hands to an ordinary actor. It is now refused: `getServiceId<Tag>()` gives
  `{0, core}`, `addActor` returns `NotFound` and `addRefActor` an invalid handle without constructing the service, a
  CRIT line names the tag and a debug build asserts. Once every core is gone the next use registers it: load an
  image that brings service tags before `Main::start`. A registration that would take the 65535th id
  (`BroadcastSid`) is refused the same way. And a tag that registers between the first `core(index)` and `start()`
  -- after `addActor` promised a core's ordinary actors their ids, before that core's pool exists -- fails that
  core's start: a CRIT names the core and the tag, `hasError()` reports it, where the core used to start with the
  promised ids naming other actors. A core that promised no ordinary id starts normally.
- **A core blocked on a STALLED peer's full mailbox drains its own inbound work instead of waiting (Huly
  QB-979).** The flush of a QoS-guaranteed event that finds the destination's ring full used to retry it up to
  512 times per pass -- 64 `spin_loop_pause()`s, then 448 `std::this_thread::yield()`s -- before leaving it in
  the pipe for the next pass, whatever this core had waiting and whatever the peer was doing. It now leaves it at
  once when the peer is stalled -- its consumer index, as this core's producer ring last saw it, unmoved over two
  refusals in a row (`kFlushStallRefusals`): a peer held in one long handler, or itself blocked on this core's
  ring -- and this core has inbound work: a peer's ring holds events, the self pipe holds the last pass's
  same-core pushes, or the io loop has something to deliver. A peer that is draining, however slowly, keeps the
  whole budget, and so does a core with nothing else to do, where the yield phase is what gives an oversubscribed
  peer the CPU. The shape that found it is `savina/barber` at two cores (qb-vs-others
  `benchmarks/savina/barber.md`): the factory's core drains nothing during the reference's one-handler
  production, its ring from the barber's core fills after ~340 customers, and the barber's core spent its passes
  in the backoff -- 94 285 blocked attempts per run, the two-core cell at 95 % of the one-core time. Measured on
  WSL2 g++-14 against `9aebf2fc` (three physical copies a side, seeded random order, eight rounds; the control's
  copy spread as the yardstick): barber 2c-spin and 2c-park -28.6 / -28.8 % (spread 0.3-0.5 %),
  bank-transaction 2c -4.9 % (2.4 %), every other Savina cell and every dev/bench case level but one, nqueens 2c level
  (its two schedules at 33 % / 36 % of the repetitions, n = 72). The one residual cost: `savina/big` at two cores on g++,
  +1.4 / +1.5 % (spin / park) with the rule inline, +2.0 / +1.6 % with its refused-event branch out of line (the
  form shipped here), +1.1 / +0.9 % on a pair built with `-falign-*` on both sides -- a census of 40 interleaved
  launches per configuration each time, bootstrap 95 % CIs excluding zero; ~0.3 ns per flushed run. The rule's code
  never runs there (`sends_blocked` 0 on both cores): it is the compiler's schedule of `__flush_pipes__`'s
  run-gathering loop, which g++ and MSVC redo whenever the function changes, however cold the change -- shown by
  four controls in the same session: the control plus 640 bytes of never-executed code is level (not size or
  aliasing), the rule with its new members at the class tail keeps the cost (not member layout), the aligned pair
  keeps it (not alignment), the control's own function body with two cold calls recompiles differently too, and
  the loop isolated in a function of its own is worse (+6.5 %: a call and a vectorised counter update per run).
  Bounded to the run-heavy cells that never block (chameneos, counting, ping-pong, thread-ring level), Windows
  level (+0.5 % inside 0.6 %); recorded in qb-vs-others `docs/TUNING.md` §21.8; Windows MSVC 19.51: barber 2c-spin and 2c-park
  -29.5 / -29.2 % (spread 1.1 / 0.7 %), every other cell inside its spread (nqueens 2c -0.1 %, bank-transaction
  +0.4 %), dev/bench's nine cases level, and a one-core ping-pong -4.6 % that is layout: no changed instruction
  runs at one core, and the pass, the receive and the direct send are instruction-identical in the /FAs listings. The stall test is what the first form of this
  rule -- bail on inbound work alone -- lacked: nqueens' master drains its ring every pass and relays the workers'
  children, and a worker that ran its own kernels instead of waiting out the budget hoarded them, so the search
  fell into its slower schedule in 72 % of the repetitions against 28 % (measured, +12 % on the cell). Nothing is
  dropped and no order changes: it is the partial bail the exhausted budget already took, taken earlier. Pinned by
  `tests/core/system/concurrency/flush-yields-to-inbound.cpp` (the first two refusals of a blocked episode spend
  the budget, every one after them tries once).
- **`CoroutineScheduler::current()` and `schedule_via_current()` bind the thread's loop scheduler when none
  is bound.** `current()` used to create a private fallback that no loop pumped, and `schedule_via_current()`
  dropped the handle in release (asserting in debug): a continuation queued before anything bound a scheduler
  was lost. Both now bind `listener::current`'s scheduler, so on a thread that never created a listener they
  create it.
- **`qb::protocol::json_packed` derives `io::async::AProtocol` directly, no longer `base::byte_terminated<IO_, '\0'>`
  (Huly QB-305).** Its message is framed by the MessagePack value, not by a byte (under Fixed). What a caller used --
  `message`, `delimiter_size`, `end`, `shiftSize()` -- is unchanged, and so is the wire; code that names the base
  class, or converts the protocol to it, no longer compiles.

- **`socket::reuse_address(true)` no longer shares the port (Huly QB-78).** It set `SO_REUSEPORT` beside
  `SO_REUSEADDR` where the system has it, so a caller asking to rebind a port in `TIME_WAIT` also let any other
  socket that set `SO_REUSEPORT` bind the same port, unasked. It sets `SO_REUSEADDR` only; sharing is
  `reuse_port(true)` or `listen_options{.reuse_port = true}`. Nothing in qb called it (`pserve` sets its own
  option), so only an explicit caller of this low-level member sees the change.

- **A `qb::io::ssl::Context` that refuses a configuration says why (Huly QB-205).** `error()` named the OpenSSL call
  and the file -- `SSL_CTX_use_PrivateKey_file failed for key.pem` -- and nothing of what was wrong with it; it now
  ends with the reason OpenSSL queued, `...: key values mismatch` for a certificate and a key that do not belong
  together, the half-finished renewal `reload_context` refuses. The thread's OpenSSL error queue is emptied after
  a refused call instead of keeping its entries (the socket layer clears it before each TLS operation already, so
  no I/O misread them). The error strings are messages, not an API: nothing in qb matched on them.

- **A connect by name tries every address, not the first (Huly QB-164).** Each connect that resolves a host name -- the
  async connector (callback, coroutine, STARTTLS) and the blocking and non-blocking socket connects -- used to stop at
  the first address of the resolver's answer: a dead first address in a DNS round-robin failed the connect. It now tries
  them in order, within the URI's family as before (IPv4 for a host name); an address that refuses, does not route,
  fails later (`SO_ERROR`) or does not answer within its share of the deadline is closed and the next is tried. The
  share is `connect_attempt_budget`: the time left over the addresses left, never under two seconds unless less is left
  -- a silent first address no longer eats the whole deadline, which stays the whole connect's. Unchanged: a failure
  past the TCP connect (the TLS handshake, a STARTTLS negotiation) is final; a socket handed over already open gets the
  first address only, its descriptor possibly carrying options; a socket type without `n_connect(endpoint)` keeps its
  own resolution and its single attempt. When the last address's TCP connect fails later (`SO_ERROR`), the failure is
  delivered at the tail of the loop turn, as a refusal at once already was -- it was delivered from inside the io
  callback before; a deadline or a TLS failure is delivered as before. Pinned by
  `tests/io/system/tcp/connect-fallback.cpp`, hermetic (given addresses: a closed port, a listener, and on Linux a
  listener whose full accept queue drops SYNs), which catches each of seven defects planted one at a time; the eighth --
  reusing a descriptor a failed connect left instead of closing it -- passes on Windows and Linux, which both accept it,
  and is kept for the systems that leave that state unspecified. A reset the peer sends during the TLS handshake is
  final too: the connector reads `SO_ERROR` for the TCP connect only, where it read it on every event and took such a
  reset for a failed connect, trying the next address -- an arm64 CI runner hit it when the closing server's reset
  beat the client's read. `AResetDuringTheTlsHandshakeIsFinal` replays that race twenty times (it failed twenty of
  twenty with the old connector on Linux), and `tcp-connector-state-machine` now holds the connector to one `SO_ERROR`
  probe per attempt.

- **Undelivered events are logged with their reason, and the log thins out (Huly QB-163).** The WARN `failed to send
  event[...]` for a unicast whose type no actor of the core registered, and the per-event `activation stash full`
  WARN, become one dead-letter line -- `dead letter #N (<reason>): event[...] from ... to ...` -- written for the
  first 16 dead letters of a core and then at each power of two, with the running count: a flood of stale ids used to
  write one WARN per event. The oversize drop keeps its CRIT and its remedy. Every dead letter is counted whatever the
  log level (`CoreStats::dead_letters`), and a `DeadLetterHandler` sees each one.
- **`Event::getDestination()` and `getSource()` copy the id as one 32-bit read (Huly QB-163).** Copied member by
  member, the two 16-bit halves of a `qb::ActorId` were re-packed by g++'s `-O3` block vectorizer into a vector
  register as soon as the router's not-found branch called out of line, and the service id that indexes the handler
  table came back out through `movd` + `pextrw` on every event routed (+1.3 % on the one-core push probe). The
  signature and the value are unchanged; the router now loads the destination once.
- **A free `async_mutex` or `async_rw_lock` is taken without suspending (Huly QB-287).** `co_await lock()`,
  `lock_read()` and `lock_write()` on a lock that is free for the caller now complete in `await_ready`, as
  `semaphore::acquire()` with a free permit already did: `co_await mtx.lock()` is no longer a yield point when nobody
  holds the mutex -- code that relied on it to let other coroutines run must `co_await sleep(0ms)`. A held lock still
  parks the coroutine in FIFO order, and every hand-off keeps the lock held until the waiter resumes, so no later
  arrival is ever served first (`MutexHandOffIsNeverBargedByANewcomer`,
  `RwLockNewReaderQueuesBehindWaitingWriterAndNoHandOffIsBarged`). The uncontended lock no longer goes through the
  scheduler at all.
- **A parked channel sender is served by its wake (Huly QB-272).** When room appears for a parked `send()` or
  `send_for()` -- a slot freed, a receiver or a `select()`/`recv_for()` that parks -- its value is handed over then,
  before anything else runs, and the sender resumes already done; it used to be woken and to deliver on resume.
  A sender reclaimed after its wake (a `when_any` loser) has therefore sent, exactly once, as a `send_for` woken
  before its timer always had. Every send path -- `send()`'s fast path, both `try_send`s and the wake -- now goes
  through one hand-off, `channel::deliver()`. The wake is one out-of-line call per receive, its empty check
  included: inlined, it made `try_recv` 45 % slower on g++-14 (the receive loop's own values spilled to memory);
  the call costs under 2 % there and nothing on MSVC.
- **`operator<<` on an io component returns the component, not its output buffer (Huly QB-292).** `async::output<>`,
  `async::io<>` and `async::buffered_io<>` returned what `publish()` returns -- the raw `out()` pipe -- so in
  `*this << a << b` every operand after the first went to the pipe directly: past the write-buffer cap, and appended
  even once the component had refused the first one and was disconnecting. Each operand of a chain is now published
  and admitted as the first was; `io_handler::stream()` / `stream_if()` fan out through the same chain, so every
  argument of a broadcast is admitted too. A chain still compiles unchanged; code that kept the returned reference as a
  pipe (`auto &p = (*this << x);`) no longer does -- `publish()` still returns the raw buffer, for that use. Pinned by
  `OutputChainedInsertionAdmitsEveryOperand`, `DuplexChainedInsertionAdmitsEveryOperand` and
  `BroadcastAdmitsEveryArgumentAgainstTheWriteBufferCap`.

- **`qb::CPU::PhysicalCores()` counts physical cores on Linux, and is `-1` where it cannot know (Huly QB-325).** Linux
  returned `sysconf(_SC_NPROCESSORS_ONLN)` as both counts, so `PhysicalCores()` was the logical count and
  `HyperThreading()` was `false` on every SMT host. It now counts the distinct core sibling sets of the online CPUs in
  sysfs (`core_cpus_list`, else `thread_siblings_list`, else the package/die/core ids). With no readable topology,
  and on a POSIX system other than Linux and macOS, it is `-1`, documented as unknown, rather than a guess; either
  count of `TotalCores()` may be `-1`, and `HyperThreading()` is then `false`. Pinned by `cpu-topology`'s fixture
  trees (SMT, no SMT, an older kernel, a hybrid part, ids repeated across packages and dies, offline CPUs, unreadable
  trees), which run on every platform, and by a live Linux check against the kernel's own sibling lists.
- **The connect, `select` and `when_all` / `when_any` awaiters are neither copyable nor movable (Huly QB-302).**
  `connect_awaiter`, `connect_with_socket_awaiter`, `starttls_connect_awaiter`, the two `select` awaiters and the four
  `when_all` / `when_any` ones each had a user-declared destructor, which suppresses the implicit move: a "move" was a
  copy, and the copy shared the state the destructor deactivates (the connects), resolves (`select`) or reclaims the
  branches through (`when_all` / `when_any`). The copy destroyed first -- a temporary, a vector's old storage --
  left the live awaiter's coroutine never resuming, with no error. They now delete both, the rule `timeout_awaiter`
  and `awaiter_base` already followed: `co_await` what the factory returns, or name it once and `co_await` the name.
  Nothing in qb, its modules or the examples copied one; code that did no longer compiles. Pinned at compile time by
  `AwaitersAreNeitherCopyableNorMovable` (`tcp-connector-state-machine.cpp`, `coroutine-combinators.cpp`) and
  `SelectAwaitersAreNeitherCopyableNorMovable` (`channel-sync-ops.cpp`).
- **Twenty-four more awaiters are neither copyable nor movable, and a guard holds every awaiter to it (Huly QB-1000).**
  The shape of QB-302 lived on in channel's send / receive and timed send / receive awaiters, the eight of `sync.h`
  (semaphore, cancellable acquire, mutex, both rw-lock locks, barrier, event, latch), the five of `cancellation.h`
  (`check_cancelled`, both `cancellable_operation` awaiters, `cancellable_sleep`, the deadline timer), the three joins
  of `coroutine_scope`, both `shared_task` awaiters, `async_generator::next()` and the quorum awaiter. Each registers
  something for its coroutine -- a queue node, a parked handle, an `on_cancel` id, a timer, a continuation slot -- and
  its destructor undoes it, so a copy destroyed first undid it for the live awaiter: a wait that never resumes, a
  permit or a lock given back twice. They now delete their copy, move and both assignments, declaration only: no field,
  flag or allocation, and no `noexcept` changed. Nothing in qb, its modules or the examples copied one (the whole tree
  builds); code that did no longer compiles -- `co_await` what the factory returns. `shared_task` handles and the
  scoped lock guards keep moving. Pinned at compile time in each owner test (`AwaitersAreNeitherCopyableNorMovable`
  and its siblings), and beside their definition for the five local awaiters no test can name; all twenty-four were
  red on the base. `scripts/check-awaiter-copy.py`, in the format-check lane, refuses an awaiter that declares a
  destructor without deleting its copy (or deriving from a base it proves does, like `awaiter_base`).
- **Public API rename: `qb::lockfree::mpsc::ringbuffer::enqueue<Index>(...)` is now `enqueue_at<Index>(...)`, with no
  alias (Huly QB-980).** Both compile-time-index forms -- one item, `enqueue_at<Index>(item)`, and the bulk form,
  `enqueue_at<Index, All>(items, n)` -- on both variants (fixed and runtime producer count); what they do is
  unchanged. The old name made the round-robin bulk form's partial mode uncallable: an explicit
  `enqueue<false>(items, n)` was ambiguous with `enqueue<Index>(items, n)` on every compiler, `false` converting to
  an index and the two templates having the same parameters, so the round-robin form could only be called with its
  default `All = true`. Under the new name `enqueue<false>(items, n)` and `enqueue<true>(items, n)` name the
  round-robin form alone, and `false` takes as many items as fit. The round-robin bulk form's `_All` is now
  `std::same_as<bool> auto`, a `bool` and never an integer: with a plain `bool`, the old index spelling
  `enqueue<0>(items, n)` / `enqueue<1>(items, n)` -- ambiguous until the rename -- compiled after it as the round-robin
  form with `All = false` / `true` on g++-14, clang-19 and MSVC (which took `enqueue<2>` too); it does not compile.
  The same holds for every other bulk overload, which is a behaviour change for a caller who spelled `_All` as an
  integer: the runtime-index `mpsc::ringbuffer::enqueue<All>(index, items, n)`, the compile-time-index
  `enqueue_at<Index, All>(items, n)` and `spsc::ringbuffer::enqueue<All>(items, n)` (both variants of each) take
  `std::same_as<bool> auto` too, so `enqueue<0>(index, items, n)` -- which read as "producer 0" and compiled as a
  partial enqueue into `index` (g++-14 and clang-19 took 0 and 1, MSVC any integer) -- and `spsc`'s
  `enqueue<0>(items, n)` no longer compile; write `false` / `true`. `false`, `true` and the default are unchanged, and
  so is the code they produce. Code that called `enqueue<Index>(...)` no longer compiles: write
  `enqueue_at<Index>(...)`. The runtime-index forms, `enqueue(index, ...)`, and the round-robin ones keep their
  names. Nothing in qb, its modules, the examples or qb-vs-others called the compile-time-index forms outside the
  test that pins them, nor spelled an `_All` as an integer: `mpsc-dequeue-parity` (`EveryBulkEnqueueOverloadForwardsAll`,
  now in both polarities on the round-robin form, `CompileTimeIndexFormsAreEnqueueAt` and
  `EveryAllPolicyIsABoolNeverAnInteger`).

### Removed

- **`qb/vendor/ska_hash/bytell_hash_map.hpp` (Huly QB-374).** Upstream's third hash table was installed with qb and
  never used: no source of qb, of the modules or of the examples includes it, and no `qb::` alias names it. It was
  also unsafe. It allocated its blocks through an `unsigned char` allocator, so a value type aligned beyond
  `__STDCPP_DEFAULT_NEW_ALIGNMENT__` sat in misaligned storage, and its empty-table sentinel was a byte array read
  as a block. A consumer that included it directly can take the header from upstream,
  https://github.com/skarupke/flat_hash_map (Boost Software License 1.0), or use `qb::unordered_flat_map`.
- **The vendored stduuid fork's upstream test suite (Huly QB-378).** `src/qb/vendor/uuid/test/`, the Catch2 v2.13.3
  amalgamation it was built with (`uuid/catch/`, which no longer compiles against glibc 2.34's dynamic `MINSIGSTKSZ`),
  upstream's CI configurations and `how_to_build.md`, and the fork's `UUID_BUILD_TESTS` option. qb never built any
  of it -- it pinned the option off and excluded the files from the install -- and tests the uuid surface it uses in
  its own suite. THIRD-PARTY-NOTICES no longer lists Catch2: no copy of it ships, in the source tree or a prefix.
- **The Android API < 24 `getifaddrs()` fallback (Huly QB-321).** `sys__ifaddrs.h` carried a ~1,100-line netlink
  replacement, derived from Xamarin.Android, for Android releases without `ifaddrs.h`. It could not compile -- two
  commented-out log calls left their argument lines live -- and Android is not a qb platform. An Android target below
  API level 24 now stops at an `#error`; every supported platform uses its own `ifaddrs.h`.


### Fixed

- **The Debug relocation guard no longer mistakes a 64-bit `ActorId` for a pointer into its own event (Huly QB-1140).**
  `SharedCoreCommunication`'s debug-only check refuses to `memcpy`-relocate a cross-core event whose bytes hold
  a pointer into the event itself (a by-value `std::string` on libstdc++, a buffer cursor). It scanned every word
  from offset 0, routing header included, and since the 64-bit identities a generation-1 `ActorId` reads
  `0x0000'0001'cc'ssssss`: an address of the band where macOS arm64 maps a process's first regions when its
  ASLR slide is small. When the per-core receive buffer landed on such a page the reply's `source` sat inside
  its own event's range and the guard aborted a Debug process on a perfectly relocatable payload -- 3 times in
  20 000 launches of `qb-core-test-system-metrics-scrape`, once in the 3.3.0 release gate's `feature-gates`
  suite, never under lldb (which disables ASLR) and never on Linux or Windows (their heaps sit elsewhere). The
  scan now starts after the three routing words, counts only a target inside the payload (a self-pointer never
  addresses the header) and ignores a payload word that merely repeats `dest` or `source`. Release builds are
  untouched (`#ifndef NDEBUG`); the guard's controls (`RelocatablePayloadDeathTest`, `RelocatablePayload`) hold
  and the fixed test survives 20 000 shuffled launches.
- **A qb installed without SSL loads again with `find_package(qb)` (Huly QB-1138).** `QB_HAS_ARGON2`
  was defined only when OpenSSL was found. A build with `QB_WITH_SSL=OFF`, or one where OpenSSL was
  missing and SSL was turned off for that reason, therefore installed a `qbConfig.cmake` containing
  `if( OR FALSE OR FALSE OR FALSE)`, and the consumer's configure stopped at "Unknown arguments
  specified". The variable is now defined on every path, which also fills the `argon2=` field of
  `share/qb/abi-fingerprint.txt`. The defect dates from 3.0.0 and went unseen because every install
  the CI made had SSL; `install-consume` now installs a build without SSL and consumes it.

- **Windows installed-header consumers (Huly QB-1131).** `sys__ifaddrs.h` now
  exposes its POSIX aliases only off Windows, so including every installed header
  no longer requires the unavailable `ifaddrs.h`. The backend selector contains
  the Microsoft CRT deprecation diagnostic at its single `getenv` read, restoring
  the consumer's warning state immediately afterwards. The installed-header guard
  recognizes CMake's native Windows include paths and passes the intended warning
  groups through clang-cl without enabling `-Weverything`.

- **Reject incomplete coroutine scheduler benchmark batches (Huly QB-1129).**
  Spawn, large-frame, timer-chain and nested-await measurements check every batch
  before publishing throughput. An expired drain reports an error and reclaims
  remaining spawned frames while their completion counter and event loop are alive.

- **Bound stationary reconnect backoff (Huly QB-608).** `qb::io::reconnect_policy::next_delay`
  stops once an integer-millisecond step no longer grows, so zero, constant and truncated fractional
  waits do not repeat work for every failed attempt. Rounding, the cap and the single final jitter
  draw are preserved. A zero wait also avoids multiplying by an infinite factor and converting NaN
  to an integer. Jitter saturates at the largest whole millisecond representable by `qb::duration`,
  preventing an overflow when a near-limit delay converts back to nanoseconds. HTTP, PostgreSQL
  and Redis use this shared policy; their connection lifecycle is unchanged.

- **Separate the cold suspension-tracking work on GCC and Clang.** The inline gate checks the process-wide count;
  the thread-local check, recording and erasure live in `note_suspension_if_tracked`, `track_then_if_tracked` and
  `forget_frame_if_seen`. MSVC retains its recorder hand-over shape. The frame allocator keeps its pool-hit path
  inline and routes empty buckets and oversized frames to `CoroutineFrameAllocator::allocate_slow`.

- **Record each task await independently of frame allocation.** Every compiler records a task's new await through
  the tail-recording path, replacing the coroutine's previous wait. This also covers a child allocated before tracking
  is enabled and a child retained across a tracking off/on cycle. The allocation-time task registry is removed.
  `ACoroutineAwaitingATaskWaitsSinceItsNewAwaitNotSinceItsOwnEarlierWait`,
  `ATaskCreatedBeforeTrackingStillLinksItsAwaiter` and `ReenabledTrackingLinksTasksThatSurvivedTheFirstPark`
  in `tests/io/system/coroutine/suspension-tracking.cpp` cover new waits, frame reuse and those tracking transitions.

- **Append broadcast snapshots directly to region storage.** `router::internal::snapshot_stack` preserves its
  region allocation and appends by store and index. The partitioned ActorId table retains both banks and full keys;
  the two-bank walk is kept as one loop on compilers that support the unroll-control annotation.

- **Keep one-bucket event copies explicit on targets without SSE2.** `event_wire::copy_reply`,
  `VirtualCore::reply_local` and `VirtualCore::forward` use a constant-size copy for one bucket, including a 128-byte
  bucket. The multi-bucket boundary follows the configured bucket size.

- **Construct public pipe wrappers in `Actor.h`.** `Actor::getPipe`, `Actor::to` and the `EventBuilder` constructor
  are inline where callers including `Actor.h` can see them, and `getPipe` resolves its destination through the
  thread's table of outbound pipes (`Pipe::__pipe_of_core__`, bound with the core by `VirtualCore::__bind_thread__`
  as `Event::__core_scope__` is): no `VirtualCore` name in `Actor.h`, and no call on the path -- a 24-byte `Pipe`
  (ActorId64) returned through memory had cost PipePush/ToPush +4 % against v3.2.1 on Apple clang 21, and an
  out-of-line accessor of the table (`pipe_buffer_for`, the first composed shape) gave back half the gain (-13 %
  where the inline shape measures -27 %). The builder initializes its owning pipe directly from that prvalue,
  avoiding an intermediate pipe copy in MSVC coroutine loops. The two full actor identities and the public builder
  API are unchanged. `VirtualCore::getProxyPipe` remains inline in `VirtualCore.h`.

- **A push, a send or a reply no longer checks a guarded static on every event (macOS validation,
  2026-10-24).** `qb::detail::type_id_for<T>()` held the type's id in a `static const` with a dynamic
  initialiser, and every enqueue of an event of a non-trivially-destructible type initialised another
  (`router::ensure_disposer`): seven instructions of guard check -- an acquire load -- per call, and the
  compiler keeps every store before an acquire alive across it, so the event header's zero-initialised
  `dest` and `source` were stored and then stored again by `fill_event`. With ActorId64's wider header
  that dead store stopped merging with the payload's, and savina/counting on one core went +10 %
  against v3.2.1 (bisected to the engine-loop commit of QB-251, which only moved the code around it).
  Both now read a constant-initialised relaxed atomic -- the id, or a flag -- and take a cold,
  out-of-line first call that registers once (idempotent under the registry's lock, so racing threads
  agree). Apple clang 21 / M4 Pro, a one-core burst of a million one-bucket events: 3.45 -> 2.24 ns a
  push (v3.2.1: 2.83), 122 -> 100 instructions per event pushed and delivered.
  Removing those instructions uncovered a stall they had been hiding: `segmented_pipe::allocate_back`
  loaded its write cursor and its limit as one 16-byte `ldp`, and a 16-byte load that overlaps the
  8-byte store of the cursor the previous allocation left in the store buffer cannot be forwarded,
  so a reply followed by a push on the same pipe waited for that store to commit on every event
  (savina/big, one core: +30 % against v3.2.1 with the guard gone). The read cursor now sits between
  the two write cursors (`_wcur`, `_rcur`, `_wend`), two 8-byte loads: big 1c -12 %, counting 1c -23 %.

- **Async TCP connector startup releases retained work on exception (Huly QB-169).**
  `run()` invalidates attempts, unregisters its I/O watcher, disconnects the socket it still
  owns and releases its self-hold before rethrowing. It does not generate another completion
  or close a socket already moved to an inline callback. Weak deadline timers can remain
  until they fire or the listener is cleared.


- **Empty awaiter-tracking annotations no longer borrow the next source line (Huly QB-1108).**
  The checker requires a reason on the annotation's physical line, preserving valid reasons
  under LF and CRLF. Source-comment references and their wording are also reconciled with the
  current implementation (Huly QB-1102); no executable tokens or physical code lines change.

- **The stalled-mailbox test no longer assumes full receive batches (Huly QB-1105).** Its
  previous global retry bound could reject a correct flush under ASan when the receiver drained
  smaller batches. The test now holds the consumer index fixed, allows two complete warmup
  passes and requires exactly one refusal in each of the next 64 passes before checking full,
  ordered delivery. Disabling only the stall bailout makes the same oracle observe 513 refusals
  per pass and fail. The watchdog is cleanup only; the production flush and its cost are unchanged.

- **Cache a TCP session's formatted peer IP at its socket owner (Huly QB-1106).** Repeated `ip()` reads
  reuse a successful lookup instead of calling `getpeername` and formatting it for every request.
  `ip()` still returns `std::string` by value; custom transports without `peer_ip()` retain their existing
  fallback. The cache is allocated only when a formatted IP is first requested, follows descriptor moves
  and swaps, and is cleared by close, raw release and low-level member connection attempts. Failed lookups
  and non-IP peers remain uncached. Call `invalidate_peer_ip()` after changing the peer through a raw handle
  or static socket helper. The socket layout changes; rebuild consumers under the existing
  [binary compatibility policy](./VERSIONING.md#binary-compatibility).

- **The unhandled-event disposal fixture is repeatable (Huly QB-1115).** Each run resets its
  destination and handled counters and asserts that no payload remains live, instead of masking
  a leak by resetting the live counter. Repeated and shuffled runs no longer inherit a prior run's
  destination. This is a test-fixture correction, independent of the performance decision above.

- **`Main::start()` warns when more cores spin at latency 0 than the process can run at once (Huly QB-1082).** A
  core at the default latency never parks and never yields its CPU, so with fewer CPUs than such cores they
  preempt one another and every event between two of them waits for the receiver's next time slice: an eight-core
  chain took 320 ns a hop with eight CPUs, 0.89 ms with seven and 1.29 ms with four (WSL2, the cpuset emulated) --
  with no word from qb. `start()` now counts its cores at latency 0 against `qb::detail::usable_cpus()` --
  `hardware_concurrency()` lowered to the inherited affinity mask and, on Linux, to the tightest cgroup v2
  `cpu.max` quota on the process's cgroup path (a container's or a systemd slice's) -- and says so on stderr and
  in the log, naming both counts and the remedy (a latency, or fewer cores). Nothing else changes, and no pass
  pays anything: the count is read once, before any core exists. It is the one implementation of that count: the
  benchmarks' `effectiveHardwareCores()` (Huly QB-1080) now reads it instead of a copy of its own, and gains the
  quota of a parent cgroup. Pinned by `qb-core-test-system-core-affinity` (two spinning cores on one CPU warn, one
  spinning and one parking do not) and by the fixture trees of `qb-io-test-unit-cpu-topology`.
- **`Main::start(false)` puts the calling thread's affinity back when it returns (Huly QB-1083).** The calling
  thread runs the engine's last core, which pinned it, and stayed pinned: after a one-core engine on core 1 the
  thread ran on CPU 1 alone, on Linux and on Windows, and on Linux every thread it started after inherited that
  one CPU -- a later engine's cores among them. Its affinity (Linux: its mask; Windows: its group and mask; macOS: its tag) is
  read before its core starts and put back when the core returns, after a failed init as after a run. Pinned by
  `qb-core-test-system-core-affinity`.

- **`close_after_deliver()` delivers to a peer that is still sending (Huly QB-1089).** A session a server
  accepted disposed as soon as its output was written: its server released it, and the transport's destructor
  closed a socket whose input was unread -- which TCP turns into a reset. The reset failed the peer's next send
  everywhere (EPIPE on Linux: a client still uploading 4 MiB, 20 runs in 20, WSL2 g++ 14), and on Windows it
  also dropped the answer the peer had received and not yet read -- the very reply `close_after_deliver()`
  promised: "goodbye" lost 9 runs in 10 (WSAECONNRESET), and qbm-http's 413 to an oversized upload lost 39 in
  40, MSVC 19.51 Release. QB-1060 had fixed the standalone half (a half-close, the descriptor kept); a server's
  session now closes after its peer: once the output is delivered and `event::eos` reported, its sending side
  is shut down -- the peer reads everything, then EOF -- and what the peer still sends is read and dropped until
  it closes, the socket fails, or `linger()` elapses; then `dispose()` runs. The bound's timer only flags the
  expiry and feeds the io watcher, so the session that owns it is never disposed from under it; a server's
  teardown destroys a lingering session without waiting; `extractSession()` takes one out of the linger
  (`io::cancel_linger()`). The ok read and write paths do not test it: the dispatch reaches it only once
  nothing was read or written, and the drain check every write passes is instruction-identical (MSVC `/FAs`
  of `io<>::on(event::io)`, `handle_write`, `process_messages`). A TLS session is half-closed at the TCP
  level, as `detail::end_transport` does. Witnesses: `qb-io-test-system-text-protocol-roundtrip`
  (`CloseAfterDeliverReachesAPeerStillSending`, red on both platforms before; the linger's life cycle: the
  peer's close, the bound, a zero linger, `disconnect()`, the server's teardown, `extractSession()`).
- **An ask an actor addresses to itself is answered by its handler (Huly QB-1100).** A self-ask's request and
  its reply carry the same correlation id to the same actor, so `resolve_ask` -- called by the asker's own
  `on(E&)`, and by `qb::answer` -- matched the REQUEST and resumed the ask with it: the handler never ran and the
  asker read an unanswered envelope, without an error. Every form did it: `qb::ask` by value and emplace,
  `qb::ask_by`, `qb::ask_all` and `qb::ask_any` over targets that include the caller, and `qb::ask_stream` (its
  request came back as the first chunk). A self-ask is now told apart at send time, by one compare, and made a
  self-ask's out of line: the first arrival of its id at the actor is the request and reaches the handler -- also
  when the handler checks it again (`qb::answer` after a `resolve_ask`) -- and the next one is the answer,
  whatever its form: `reply()`, `push_reply()`, a copy of the request, a freshly built event, or the request
  answered by another actor it was forwarded to. A self-ask while the actor is still in its `onInit()` (before
  or after its first suspension) cannot be answered -- its handlers run once `onInit()` completes -- and now
  throws `std::logic_error` at once instead of waiting for its timeout; `qb::ask_stream` throws it from the call.
  The event header is untouched. Cost, callgrind on `qb-core-bench-ask-roundtrip` (same core, g++-14 Release,
  100 000 asks): the send path pays the compare (+3 instructions an ask), `ask_deliver` tests the owner before
  the delivery pointer (-1 an arrival, two arrivals an ask), 1364.0 -> 1365.1 instructions an ask. Pinned by
  `qb-core-test-system-ask-self`.

- **The qb-core benchmarks size their engines to the CPUs the process may run on (Huly QB-1080).**
  `qb::bench::effectiveHardwareCores()` returned `std::thread::hardware_concurrency()`, the machine's online
  CPUs, so a container whose cpuset held 6 of its host's 20 CPUs built the eight-core cells: eight VirtualCores
  at the default latency, which never park, on six CPUs. A cross-core hop then waits for a preempted core's next
  time slice -- 320 ns a hop with eight CPUs, 0.89 ms with seven, 0.92 ms with six (a 2 000-round-trip
  eight-core chain, WSL2 g++ 14, the cpuset emulated) -- and the superproject's benchmark lane timed out on
  `pipeline-chain-latency` 8c and `ask-all-fanout` on every run since its runners' slots shrank to six CPUs.
  It now counts the CPUs this process may run on, read once during static initialisation:
  `hardware_concurrency()` lowered on Linux to the size of the affinity mask and to the ceiling of a cgroup v2
  `cpu.max` quota. An unrestricted host registers exactly the cases it did (21 binaries, identical
  `--benchmark_list_tests`); a six-CPU slot registers no cell wider than six cores and spreads the scatter
  benchmarks over six. Benchmarks and docs only.
- **The event loop's wake pipe discards its `read()`/`write()` results explicitly, and qb no longer
  compiles `src/qb/ev` with `-Wno-unused-result` (Huly QB-1079).** The results are ignored on purpose (a
  non-blocking write fails only with `EAGAIN` when a wake is already pending; a drain fails only on an
  empty pipe), but the mask that hid the warning also hid any other ignored result, and qev's white-box
  test, which compiles `ev.c` without it, warned four times under a fortified glibc (gcc 13, Ubuntu
  24.04). `ev.c` now says why at the call sites, the mask is gone, and the object code is unchanged
  instruction for instruction (162/162 functions under gcc 14, 135/135 under clang 19). Shared
  byte-for-byte with qev.
- **qb builds against OpenSSL 4 (Huly QB-1076).** OpenSSL 4.0 made `ASN1_STRING` opaque, and the certificate
  accessors of `qb::io::tcp::ssl::socket` -- the serial number and the `DNS:` / `IP:` subject alternative names of
  `get_peer_certificate_details()` and `get_peer_certificate_chain()` -- read its `data` and `length` members: with
  OpenSSL 4's headers `qb-io` stopped compiling (`member access into incomplete type 'ASN1_OCTET_STRING'`), which is
  what a macOS user gets from Homebrew today, `openssl` being `openssl@4`. They read through `ASN1_STRING_get0_data()`
  and `ASN1_STRING_length()` now, which every OpenSSL qb supports has, and print the same bytes: the SAN test pins the
  exact strings and a three-byte serial, and passes unchanged on the old code under OpenSSL 3. The TLS tests that no
  longer compiled against OpenSSL 4 (`X509_get_subject_name()` returns a `const X509_NAME *`) or called functions it
  deprecates (`X509_NAME_get_text_by_NID`, `X509_cmp_time`, `X509_cmp_current_time`) build their certificate names
  and read their dates through calls both versions have. Verified on OpenSSL 4.0.3 (with ngtcp2 1.25.0 built against
  it) and 3.5.7 on Linux, and 3.6.3 on Windows.

- **A QUIC client fails its handshake when OpenSSL refuses the server name it is to verify (Huly QB-1076).** The
  native client bound hostname verification with `SSL_set1_host()` and ignored its result. OpenSSL 4.0 validates the
  name before installing it -- a single character, a label over 63 bytes, a trailing dot are refused -- and a refused
  name left no target: the client checked the chain alone and accepted a trusted certificate issued for any host.
  The target goes in through `X509_VERIFY_PARAM_set1_ip_asc()` for an IP literal and `X509_VERIFY_PARAM_set1_host()`
  otherwise -- what `SSL_set1_host()`, deprecated by OpenSSL 4.0, does -- and a target OpenSSL refuses fails the
  handshake, as the TCP transport's does. Under OpenSSL 3 every such name was installed and nothing changes. Witness:
  `QuicHandshakeNativeBackend.VerifiedClientBindsItsServerNameAndFailsClosedOnARefusedOne`, the first QUIC case with
  `verify_peer` on (it trusts the committed `CN=localhost` certificate through `SSL_CERT_FILE`): on OpenSSL 4.0.3 a
  client asking for `x` connected to the `localhost` certificate before the change and is refused after it; on 3.5.7
  it is refused both ways.

- **The signals of an engine's start: handled from before its first core, counted from its own start (Huly
  QB-1070, QB-364).** `Main::start()` installed its default handlers (SIGINT, SIGTERM, the Windows console bridge)
  only once every core had passed the start barrier, or just before the caller's core in a synchronous start; an
  actor's `onInit()` and its first passes run before that, so a SIGTERM raised then met the disposition the process
  had before the engine -- by default its end, with no teardown -- and a console CTRL_BREAK too (the intermittent
  `ConsoleBreakLandsAsSigtermViaTheBridge` under load). `start()` also zeroed the process-wide signal counts for its
  fresh cores, under the cursors of any engine already running: a signal raised before the second start and not yet
  scanned was erased, and one already delivered was replayed once the counts moved again. `start()` now reads the
  counts, installs the handlers, then launches its cores, and each core takes that reading as the signals it has
  delivered (`detail::signal_mark`, carried by `CoreSpawnerParameter`): a signal raised during the start is the
  first pass's to deliver, every engine delivers each signal raised after its own start once, and nothing is reset.
  Neither `Main` nor `VirtualCore` changes size; the pass is untouched. Witnesses:
  `qb-core-test-system-sigterm-shutdown` -- `ASigtermRaisedWhileTheEngineStartsStopsIt` (and the SIGBREAK twin on
  Windows; raised from an `onInit()`, deterministic), `AnotherEngineStartingDoesNotEraseATerminalSignal` and
  `AnotherEngineStartingNeitherLosesNorReplaysSignals` (the running engine raises, then holds its pass while the
  other one starts).

- **A broadcast to a core the engine does not run reaches no actor (Huly QB-268).** Every id outside the engine's
  core set aliases the first core's pipe and mailbox (`CoreSet::resolve` gives it index 0), so an event to such a
  core lands on the first core. A unicast found no actor there and was a `not_found` dead letter, but a
  `BroadcastId(c)` was fanned out to every actor of the first core: on an engine of cores 1 and 3, a `push` to
  `BroadcastId(2)` reached core 1's actors, and a `KillEvent` so addressed killed them all. The router asks
  `qb::Event::__broadcast_here__` before it fans a broadcast out (`router::internal::scopes_broadcast`, on the
  broadcast branch only), and so do the default events' resolver and the branch that meets an event nobody
  subscribed to: a broadcast naming another core reaches no actor, is reported once as a `not_found` dead letter
  by the core it reached, and is disposed. Unicast routing is untouched: the receive loop runs 53 instructions an
  event against 54 before (callgrind, g++-14). The question is one inline compare of the broadcast's core with the
  thread's -- `Event::__core_scope__`, a `thread_local` bound with `VirtualCore::_handler` by
  `VirtualCore::__bind_thread__`, their one writer -- and only the report is out of line
  (`Event::__broadcast_elsewhere__`). Asked out of line, as it first landed, the call cost a broadcast receipt 18
  Ir on g++ and 3.4 ns on MSVC (`semh::route_broadcast` 82 to 86 instructions; `BM_Fanout_Deliveries<Broadcast>`
  with eight sinks +4.0 % [+3.0, +5.0], three physical copies in a seeded order, A/A +-1.0 %); inline, the receipt
  runs six more instructions on MSVC (the TLS load, the compare and its branch; the cold report after the walk),
  five on g++, and the cell is level with develop (+0.6 % [-1.1, +1.3] on MSVC). Witness: `qb-core-test-system-dead-letters`
  (`ABroadcastToACoreTheEngineDoesNotRunReachesNoActor`: absent cores 0, 2, 5 and 300 through `push`, `send`, a
  default event and an unsubscribed type, from another core; valid broadcasts and the unicast to an absent core as
  controls).

- **`CoreStats::io_events` counts the core's own io callbacks (Huly QB-357).** It copied the io loop's lifetime
  count, and a synchronous engine (`start(false)`) runs its last core on the calling thread, whose loop outlives
  the engine: every engine after the first on a thread reported the io callbacks of those before it. The core
  now takes the loop's count when it is built and reports the difference; the loop's own counter is not reset,
  so what a standalone qb-io user reads on that thread is unchanged. The base sits in the slot of the redundant
  `dead_letters` total, which is now summed from its reasons when asked: no member of `VirtualCore` moved and its
  size is unchanged. Witness: `qb-core-test-system-core-stats` (`ACoreCountsOnlyItsOwnIoCallbacksOnAReusedThread`:
  the second synchronous engine on a thread reported its predecessor's callback before running any).

- **`CoreStats::sends_blocked` counts a refused direct publication (Huly QB-356).** A cross-core `send`, `reply`
  or `forward` publishes straight into the peer's ring; when the ring is full the event goes to the outbound pipe
  and the flush delivers it later. That refused attempt met a full mailbox as a refused flush does, yet only the
  flush's attempts were counted, so the counter missed exactly the backpressure a request/reply exchange meets.
  Each refused direct publication is now one blocked attempt; the flush counts its own retries as before. The
  refused paths are out of line: `send(Event const&)`'s in `VirtualCore::__send_unpublished__` -- the published
  reply runs 25 instructions against 26 before, the same-core reply unchanged (callgrind, g++-14) -- and
  `send<E>`'s in `VirtualCore::__send_blocked__`: inline, MSVC laid the counter's increment between the published
  path and the epilogue, a taken jump on every published cross-core `send<E>` (91 instructions against 89;
  `BM_Ask_RoundTrip_CrossCore` +1.2 % [+0.0, +2.0]); out of line, the published path is develop's instruction
  stream again with the cold call after the `ret` (`BM_Ask_RoundTrip_CrossCore` -0.9 % [-1.5, +0.2] against
  develop, three physical copies in a seeded order; `BM_Ask_Scatter<Any>` +0.6 % [+0.3, +1.3], at the spread of
  its own copies), and g++, which inlines `send<E>` into its callers, had placed the branch cold already.
  Witness: `qb-core-test-system-core-stats` (`ADirectPublicationRefusedByAFullMailboxIsOneBlockedAttempt`:
  `send<E>`, `forward` and `reply` into a full ring, one each, and both QoS-2 events delivered after).

- **`icase_basic_map::convert_key` and the map's move members are `noexcept` only when what they run is (Huly
  QB-1074).** `convert_key` builds the folded key as a `std::string`, so an exhausted heap throws `std::bad_alloc`
  out of it, and its `noexcept` turned that into `std::terminate()`; it is no longer `noexcept` (no caller in qb or
  the modules relied on it). The defaulted move constructor and move assignment were declared `noexcept` whatever
  the base map's move does -- MSVC's `std::map` allocates its sentinel in its move constructor -- and are now
  `noexcept(std::is_nothrow_move_constructible_v<_Map>)` / `..._assignable_v<_Map>`: `qb::icase_unordered_map`
  keeps its `noexcept` move, an `icase_map` is as nothrow as the standard library's `std::map`. Witness:
  `qb-core-test-unit-unordered-map-contract` (`IcaseMapNoexcept.*`: an injected `std::bad_alloc` out of the
  conversion and out of the base's move, which terminated before).

- **A standalone io object's `dispose()` ends its transport (Huly QB-1060).** `input<>`, `output<>` and
  `io<>` stopped a standalone object's watcher -- a client's, an acceptor's -- and left its transport as it
  was until the object connected again or was destroyed: the peer of a `disconnect()`, or of a connection
  ended by a framing error, never saw EOF, so a server kept the connection and the work it routed for it
  alive (qbm-http's HTTP/2 client met it as QB-1021 and closed its socket by hand), and a client whose peer
  hung up stayed in CLOSE_WAIT. `dispose()` now ends the transport once the watcher is stopped, after
  `on(event::disconnected&&)`, which still sees it as the connection left it, and before
  `on(event::dispose&&)`, which may free the object. When the peer's EOF or a socket error ended the
  connection the transport is closed (`disconnect()` when it has one, then `close()`). When the object
  ended it -- `disconnect()`, a framing error, a size guard, the end of `close_after_deliver()` -- only its
  sending side is shut down: the peer reads EOF once everything queued has left, and nothing is reset. A
  close there would reset a peer whose bytes are still unread: its next send fails, and on Windows it also
  drops what it received and has not read yet -- closing outright cut the 64 MiB reply of the QB-294 test
  2 MB short there. The descriptor then stays with the object until its destruction or its next transport, as before,
  and an acceptor keeps its port. A hook that closes the transport again does nothing; a transport installed
  from inside `on(event::disconnected&&)` is the one ended. A server's session is unchanged: its server tears
  it down. Witnesses: `qb-io-test-system-standalone-dispose-ends-transport` (a tcp client: EOF after a
  `disconnect()`, no reset with input left unread, no CLOSE_WAIT after its peer's EOF) and the three bases in
  `async-bases-framing`.

- **The embedded event loop: seven defects of the loop and of its Windows backend (qev, Huly
  QB-315, QB-316, QB-317, QB-337, QB-340, QB-724, QB-736).** Windows: the `SOCKET <-> fd`
  registry grows its free list with its fd table, committing each size after its `realloc`
  succeeded, so a release never allocates and an allocation failure can no longer leave a
  capacity with no storage behind it (the next release wrote through it); stopping one of several
  watchers on a socket no longer deletes the wepoll registration the others still need (only the
  last watcher deletes it, and a watcher restarted on the fd before the next pass is registered
  again); the clock caches of `ev_win32.c` are initialised once under `InitOnceExecuteOnce` and
  read with acquire loads, and wepoll's "initialised" flag is an acquire/release pair. Everywhere:
  `ev_now_set`'s realtime refresh recomputes the periodics only on a real wall-clock jump, as the
  loop's own update does; `ev_async_pending` is an acquire load; an `ev_once` still waiting when its
  loop is destroyed is freed, without its callback. Hot paths: on MSVC x64 `ev_run` and
  `ev_now_set`'s per-pass path compile to the same instructions, and the QPC clock read is two
  instructions shorter (an integer test replaces the FP compare and its parity branch). Witnesses
  in qev's suites (`test-win32-internals`, `test-wepoll`, `test-loops`, `test-watchers`), each red
  before.
- **The embedded loop's realtime timerfd recomputes the periodics only on a wall-clock jump (qev,
  Huly QB-1055).** With `EV_USE_TIMERFD` (off by default in qb), its callback recomputed every
  periodic whenever the timerfd woke -- also when its own seventeen-day deadline ran out, when first
  armed, and after a fork -- pushing a due periodic past its fire. It now makes the jump test of the
  loop's own time update. The default build's code is unchanged, instruction for instruction.
  Witness in qev's white-box `test-linux-internals`, red before.
- **The embedded loop's libevent layer: `event_del` cancels an activation still pending (qev, Huly
  QB-712).** A timeout made pending by `event_active` ran its callback after `event_del`, which
  stopped the timer only when it was active; the io watcher of an event with no fd interest had
  the same hole. Both are stopped unconditionally now. `src/qb/ev/event.c` is compiled only with
  `QB_EV_LIBEVENT_COMPAT=ON`, OFF in qb; witness in qev's `tests/test-event-compat.c`.
- **`<qb/ev/ev++.h>`: a direct call `w (revents)` compiles and hands the callback its loop (qev,
  Huly QB-312).** It passed the watcher where libev's callback takes the loop, so any use failed
  to compile; it now invokes the callback as `ev_invoke` would. The same shared header carries two
  fixes for profiles qb does not build: `ev::embed::start (loop)` embeds that loop instead of
  moving the watcher to it (QB-313; `embed` is outside qb's watcher families), and the header
  compiles under `EV_MULTIPLICITY=0` (QB-711; qb builds with multiplicity). Witnesses in qev's
  `tests/test-cxx.cpp`, run by its build matrix in both profiles.
- **The embedded loop's io_uring backend watches descriptor 0 and keeps a loop handed between
  threads working; its Linux aio backend frees its arrays (qev, Huly QB-336, QB-744, QB-338).**
  Under `QB_EV_BACKEND=iouring` a watcher on fd 0 never fired: its first poll is tagged 0, which
  the completion drain skipped as a sentinel. The ring was created `IORING_SETUP_SINGLE_ISSUER`, so
  a loop called from a second thread -- one at a time, as qev's contract allows -- aborted through
  `ev_syserr` on that thread's first submission (`EEXIST`); and a poll whose submitting thread had
  exited, which the kernel completes `-ECANCELED`, was dropped without a re-arm. qb's cores keep one
  loop per thread for life, so those two are reachable only by code that moves a loop itself. The
  aio backend (`QB_EV_USE_LINUXAIO`, OFF here) kept its iocb table and submission batch past its
  teardown and past its fallback to epoll. `src/qb/ev/ev_iouring.c`, `src/qb/ev/ev_linuxaio.c`;
  witnesses in qev's `tests/test-loops.c`. The io_uring drain is level in executed instructions at
  one completion per pass and one fewer per extra completion (callgrind).
- **The native QUIC writer no longer zero-fills its packet buffer before every write (Huly QB-1057).**
  `drain_transport` value-initialised its 1200-byte `NGTCP2_MAX_UDP_PAYLOAD_SIZE` buffer on each writer
  iteration (an inline 150-qword `rep stos`), although ngtcp2 writes every byte it reports as written and
  the writer copies exactly those bytes out. The buffer is now left uninitialised. Callgrind, WSL2 g++-14
  Release, one stream and 300 sends, runs moving the same data: 9,342 instructions per send before
  (A/A 0), 8,883-8,891 after (A/A 0.09 %), -4.9 %; the writer's own cost per call drops from 215 to 99.
  Valgrind memcheck reports the same single pre-existing ngtcp2-internal context before and after, while a
  control copying 8 unwritten bytes is caught at `sendto`; clang-analyzer finds nothing.
- **The QUIC stream-session cap refuses new streams, never one it already admitted (Huly QB-329).**
  `io_handler` tested `set_max_sessions()` before looking the `{connection_id, stream_id}` pair up, so
  once the registry was full every later chunk of an admitted stream -- one opened by `stream_started`
  before its first byte included -- was refused and the facade reset it with code `1`. The lookup now
  comes first: an admitted pair resolves whatever the cap says, and lowering the cap evicts nothing.
  Pinned in `tests/io/unit/quic/quic-adapter.cpp` (`ExistingSessionLookupAndSessionCapRejection`,
  `StreamSessionCapRejectsExtraRemoteStreamsAndResetsStream`), both red before the fix.
- **A QUIC creation hook that removes its new session refuses the stream instead of crashing the feed
  (Huly QB-331).** `registerSession` returned the session it had just created even when the
  `on(StreamSession&)` hook had unregistered it or cleared the registry -- a pointer to a session freed
  as the call returned -- and the data path then looked the session up again and dereferenced the empty
  result. Registration now reports what the registry holds once the hook returns: `nullptr` after a
  removal (the facade resets the stream with code `1`, as for a capped stream), the replacement when the
  hook installed another session under the same pair. The data path admits once and keeps that owner
  alive across the protocol handlers, one hash lookup fewer per chunk. Pinned by
  `CreationHookRemovalMakesRegistrationReportNoSession` and
  `CreationHookRemovalRefusesStreamDataInsteadOfFeedingAMissingSession`; the second crashed with
  SIGSEGV before the fix.
- **A QUIC server stream opened on the default connection carries its real connection id (Huly QB-330).**
  The single-argument forms pass connection id `0`, documented as "the sole/current connection". On a
  server the native backend opened on its only child, but the endpoint handed back a stream (and the
  facade keyed a session) with the caller's `0`; every later flush or send then addressed connection
  `0`, which the native server does not have, and its output was consumed and dropped. The endpoint now
  tracks its connected peers from `connected` / `connection_closed` and resolves `0` to the sole one
  before calling the backend: the handle and the session carry the real id, and single-argument sends,
  resets, stops, credit and closes reach that peer. Behaviour decision: opening on `0` throws
  `std::runtime_error` when the server has no connected peer or several, instead of guessing; an
  explicit id is unchanged, and a mutator addressed to `0` with no sole peer still reaches no
  connection. Pinned by `DefaultConnectionAddressesTheSoleConnectedPeerByItsRealId` and the
  `SolePeerConnection` case of `QuicServerInitiatedStreamTest.ReachesClient` (the client never received
  the server's bytes before the fix; the `ExplicitConnection` case is the control).
- **A QUIC stream reset with application error code 0 closes as a reset, not as a clean finish (Huly QB-335).**
  The native `stream_close` callback took `app_error_code == 0` for a clean close and ignored the
  `NGTCP2_STREAM_CLOSE_FLAG_APP_ERROR_CODE_SET` flag that says a code was set, so a reset or stop with the
  valid code `0` reached both peers as `stream_close_reason::finished`, each preceded by a synthesised FIN
  nobody sent (the `server` / `connector` facades, which drop a stream's session on its reset event, would
  admit a new one for that FIN). The
  flag now decides: a set code, `0` included, closes as `reset` with that code, and only a clean close may
  synthesise a FIN. Pinned by the `ApplicationCodeZero` case of
  `QuicStreamResetTest.PeerObservesStreamResetFromServer`, which now pumps until both peers' full close
  (`ApplicationCode0x42` and `CleanStreamCloseSynthesisesFinOnLocalUnFinnedReadHalf` are the controls).
- **A QUIC stream without flow-control credit no longer holds back other sends or keeps the writer spinning
  (Huly QB-333).** The native writer only ever offered ngtcp2 the oldest queued chunk: when that stream's
  credit was spent it stopped the whole pass, so other streams and the DATAGRAMs waited behind it, and with
  the connection's credit spent the DATAGRAMs (never flow controlled) waited too. And `wants_write()`
  reported any queued data, so an endpoint kept `EV_WRITE` armed on the always-writable UDP socket and
  re-ran the writer on every loop pass until credit arrived. A stream refused for lack of its own credit is
  now set aside with its later chunks, in order, until the peer's `MAX_STREAM_DATA` reaches ngtcp2's
  `extend_max_stream_data` callback; a spent connection credit still lets DATAGRAMs and control frames
  out; and `wants_write()` reports only a due attempt (a read, a credit grant, encoded packets), never
  refused data. Measured with callgrind on WSL2 g++-14 Release (deterministic instruction counts, three
  runs a side): an endpoint idling 1000 loop passes with only refused data queued made 1001 writer
  attempts and executed 3.10 M instructions before, 2 attempts and 0.54 M after; on the common send path
  (one stream, ACKs flowing) the writer costs about 4 instructions more per call and `send_stream_data` 6,
  roughly 12 per send of some 9,300 (the parking path is out of line and cold). Pinned by
  `QuicCreditBlockedHeadTest.BlockedHeadLeavesOtherWorkSendableAndTheWriterIdle` (per-stream and
  connection credit) and `QuicEndpointLoop.CreditBlockedStreamLeavesTheWriterIdle`, red before the fix;
  `TxBatchBudgetFlushesLargePayloadAcrossPolls` (congestion-limited, ACK-driven) is the control.
  `CreditBlockedStreamParksBehindQueuedWorkInOrder` covers a refusal with another stream queued behind
  the head and bytes sent to a parked stream; `ResetOfACreditBlockedStreamReleasesItsQueuedData` proves a
  reset releases the parked chunks from the send caps (red with that release removed).
  `EnforcesPreConnectionSendQueueLimits` no longer expects a backend with no connection to report
  `wants_write()` for queued data.
- **A CSPRNG failure no longer leaves a QUIC listener's Retry secret zeroed for good (Huly QB-334).**
  `ensure_retry_secret()` ignored `fill_random()`'s result and marked the secret ready anyway; the fill
  zeroes the buffer on failure, so one failed `RAND_bytes` made every Retry token of that listener minted
  and verified under an all-zero key for the rest of its life, and a later successful RNG never replaced
  it. The secret is now ready only after a successful fill; while it is missing an Initial is dropped
  (fail closed: no Retry, no unvalidated admission) and the next Initial draws again. Pinned by
  `StatelessRetrySecretFailureFailsClosedThenRecovers` in `tests/io/system/quic/quic-handshake.cpp`,
  through a test-build-only failure hook in `fill_random()` (`QB_IO_QUIC_TEST_HOOKS`, absent from
  installable builds); before the fix the failed fill left a ready, zeroed secret that minted a Retry.
- **Socket portability (Huly QB-1003).** `IN4_IS_ADDR_LOOPBACK` / `IN4_IS_ADDR_LINKLOCAL`, qb's own outside
  Windows, masked the host-order low bits of `s_addr`, which holds the octets in network order: 127/8 and
  169.254/16 were read from the last octets on a big-endian host. They read the first octets through `ntohl`
  now. `test_nonblocking()` returned the raw `O_NONBLOCK` bit (2048 on Linux) where it documents 1, took a
  failed `fcntl()` for "non-blocking", and the Windows member answered 0 for a closed socket; it answers
  1, 0, or -1 when the mode cannot be read.
- **An async TCP connect that fails after its watcher no longer survives a loop teardown (Huly
  QB-873).** A connect in progress arms an io watcher and a self-hold the watcher's teardown hook breaks.
  When the readiness reported the failure (`SO_ERROR`) and no address was left, the watcher went away and
  the failure was deferred with a capture of its own, leaving the self-hold set: a `listener::clear()`
  that dropped the deferred failure before it ran left the connector and the user's completion callback
  alive, unreachable. The deferred failure now takes the self-hold over.
- **One generation of deferred callbacks per `run()` call (Huly QB-448).** A callback deferred by a
  deferred callback ran in the same `run(EVRUN_NOWAIT)` call: `run()`'s own drain after the loop took
  what the in-loop drain had left for the next turn, and when the loop invoked a fed watcher on entry
  (`disconnect()` feeds one) the in-loop drain ran there and its zero-delay re-arm fired in the same
  call's iteration. The in-loop drain now serves blocking runs only (`run(0)`, `EVRUN_ONCE`, which hand
  it what was queued before them); a non-blocking call drains once, at its tail, after every watcher it
  invoked. A bare `defer()` no longer makes the loop run at all (callgrind: 475 -> 156 instructions a
  pass that defers one callback), and the drain's body is out of line behind an inline emptiness test,
  which leaves the actor-only pass instruction for instruction as it was but for one alignment `nop`.
- **`listener::clear()` drops the work deferred while it tears down instead of running it (Huly
  QB-276).** Its first purge dropped what was queued before the call, but what the teardown released
  after it -- the capture of a loop-owned `callback(fn, delay)` timer, a coroutine its flush passes
  resumed -- could `defer()` again, and those flush passes ran it. `clear()` now holds the drain guard
  for the whole call and drops the queue again on its way out; called from a deferred callback, it ends
  that drain, so a callback deferred after the clear runs on the next turn.
- **A loop whose only deadline is a periodic fires it under non-blocking passes (Huly QB-275).** The
  pass that does not run the loop judged deadlines on `ev_timer_count_addr`, which counts `ev_timer`
  watchers only, so a loop holding an `ev_periodic` and neither a timer nor an fd never ran under
  `run(EVRUN_NOWAIT)`: a busy or latency-0 `VirtualCore`, `run_until` and `run_for` never fired it, and
  one beside a quiet socket fired at the cadence's next poll, up to a `setIoPollInterval` late. The gate
  now reads qev's periodic count (`ev_periodic_count_addr`, through the new `ev::loop_ref::periodic_count_addr()`)
  beside the timer count and judges the earliest deadline of either through `ev_timer_next`, as it judges
  a timer's. A far periodic still costs no loop pass.
- **`QB_ARCH` and its `QB_ARCH_*` definitions name the compiler's target, not the host's processor (Huly QB-1004).**
  They were read from `CMAKE_SYSTEM_PROCESSOR`, the host's processor unless a toolchain file cross-compiles: a Visual
  Studio `-A ARM64` configure on an x64 host -- Ninja under an `x64_arm64` prompt, clang-cl
  `--target=aarch64-pc-windows-msvc` -- built arm64 code as `x64`, without `QB_ARCH_ARM64` (which `cpu-topology.cpp`'s
  preprocessor check refuses), and an x64 build on an ARM64 Windows host got `QB_ARCH_ARM64`. An MSVC-family
  compiler's `CMAKE_CXX_COMPILER_ARCHITECTURE_ID` (`x64`, `X86`, `ARM64`, `ARM64EC`, `ARMV7`) now decides; every other
  toolchain still names its target in `CMAKE_SYSTEM_PROCESSOR`. Pinned by `qb-io-test-unit-target-arch`
  (`tests/io/unit/build-contracts/target-arch/`), a languageless fixture configured with the toolchain identity
  fabricated per case. The universal-macOS `-Xarch_*` warning noted on the same ticket is a Mac check, not made here.
  With `QB_ENABLE_NATIVE_ARCH`, an MSVC-family compiler got `/arch:AVX2` on any 64-bit target, an ARM64 one included
  (now reachable from an x64 host); it is given to an x64 target only.
- **A TLS handshake polled through `handshake_status()` no longer makes a socket BIO per poll (Huly QB-1004).**
  `qb::io::ssl::attach_socket` called `SSL_set_fd` every time -- a new socket BIO allocated, the previous one freed --
  and `handshake_status()`, polled until the handshake completes on a client and on an accepted socket alike, attaches
  on every call. A descriptor already attached both ways is now left as it is; another descriptor is attached afresh.
  A client connection's setup frees the last connection's BIO, which keeps that connection's end of stream: a client
  reconnecting with the same socket object often gets the descriptor number just closed. Pinned in
  `SSLSocketLoopback.DriveNonBlockingConnectToCompletion` (the read BIO after every poll is the first one) and
  `SSLSocketLoopback.AReconnectAttachesAFreshSocketBio` (`tests/io/system/tcp/ssl-socket-loopback.cpp`).
- **`qb::unordered_map::merge` relinks the nodes it takes, and an empty flat table counts a bucket (Huly QB-1004).**
  `merge` built every element it took again, in a new node, and freed the source's: a pointer or reference to a merged
  element dangled, where `std::unordered_map::merge` keeps it valid -- the stability `qb::unordered_map` documents. A
  source of the same key, mapped and allocator types now gives its nodes, nothing allocated, built or freed (unequal
  stateful allocators still move the elements one by one). An empty `unordered_flat_map` / `unordered_flat_set`
  counted no bucket while `bucket(k)` answered 0 or 1, past the table; it counts one, as the node tables do. Pinned by
  `UnorderedMapContract.MergeRelinksTheNodesItTakes` and `UnorderedMapContract.BucketOfAKeyNamesABucketOfTheTable` in
  `tests/core/unit/container/unordered-map-contract.cpp`.
- **The gzip / deflate streaming providers take an input or a window past 4 GiB (Huly QB-1004).** zlib counts a call
  in a 32-bit `uInt`, and `compress` / `decompress` threw `std::runtime_error` past it, where their contract lets a
  call take part of its input and fill part of its window. They now hand zlib at most `detail::zlib_max_chunk` of each
  and report what was taken; an `is_last` call whose input was cut flushes as a non-final one -- `Z_FINISH` would have
  ended the stream on part of its input -- and the call that sees the rest finishes. Pinned by `CompressionProvider.*`
  in `tests/io/unit/compression/compression-codec.cpp`, over 4 GiB of reserved address space of which only the first
  MiBs are backed.
- **`qb::string` closes three gaps with `std::string` (Huly QB-1002).** A const char array --
  `const char raw[3] = {'x','y','z'}` -- took the non-template `const char*` constructor, `assign` and `operator=`,
  whose `strlen` reads past an array without a NUL (`std::string` does the same) -- and so did every other member and
  operator that takes a C string: `compare`, `find`, `rfind`, `append`, `+=`, `starts_with`, `ends_with`, `contains`,
  `==`, `!=`, `<`, `>`, `<=`, `>=` (and `==` / `!=` with the array on the left), `operator+` on either side. Each has a
  `C (&)[N]` form now -- `C` is `const char` for a literal or a const array, `char` for a buffer -- and its pointer form
  is a template an array argument cannot win, so every array, a literal included, is read up to its first NUL and never
  past its end. The length is `__builtin_strnlen(str, N)`, folded to a constant for a literal as `strlen` was. MSVC
  folds `strlen` alone: a const array, initialised whole by rule, has its last element tested -- a NUL there bounds
  `strlen`, folded for a literal -- and an array without one, like every mutable buffer (whose tail may never have been
  written), is read by `strnlen`. A literal `nullptr` operand -- `strlen(nullptr)`, undefined -- no
  longer compiles there (`==` / `!=` excepted, unchanged), and a literal `0`, ambiguous between the pointer and the
  `char` forms of `find`, `rfind`, `append`, `+=`, `starts_with`, `ends_with`, `contains` and `operator+`, now takes the
  `char` form, as `assign` and `operator=` already did. `operator>>` read the
  whole word into a temporary `std::string` before keeping what fitted, so a long token allocated its whole length; it
  now reads as `std::string`'s extraction does -- leading white space skipped, `width()` honoured and reset, the word
  consumed whole -- keeping the first `_Size` characters and dropping the rest as it reads, with no allocation.
  `find(needle, pos)` answered `npos` at `pos == size()` whatever the needle, and `contains("")` was false on an empty
  string; both now answer as `std::string` does. Pinned by `StringTest.AConstCharArrayIsReadWithinItsBounds`,
  `StringTest.ExtractionKeepsTheCapacityAndNeverBuffersTheWord`, `StringAlgorithmTest.AnEmptyNeedleIsFoundUpToTheSize`
  and the `StringArrayOperand` cases -- one per operation, an unterminated array read in place and one alone on the
  stack (an AddressSanitizer report before), and the call shapes callers write, checked to compile unambiguously and
  to answer as `std::string` -- in `tests/core/unit/container/string.cpp`.
- **The startup log diagnostic follows the open, not the path (Huly QB-327).** The default `LogInitializer` warned when
  `./qb.1.log` did not EXIST: a directory of that name exists, nanolog's open of it fails, and every log line was
  discarded with no word. The answer is now nanolog's own, `nanolog::log_file_opened()`, taken from the first file's
  open before the writer thread starts. Pinned by `qb-io-test-unit-logger-startup-diagnostic`
  (`tests/io/unit/build-contracts/logger-startup-diagnostic.cmake`): a fresh process in a writable directory, in one
  where `qb.1.log` is a directory, and in a read-only one (POSIX, unprivileged).
- **nanolog's records own their text, keep its whole length, and a NonGuaranteedLogger ring is never empty (Huly
  QB-366, QB-367, QB-368).** Every `const char (&)[N]` was stored in the record as a pointer -- the form meant for string
  literals, which the type cannot tell from a char buffer filled by `snprintf`, a const local array or an array member
  -- and the writer thread read it later, after the code had changed or freed it. An array is now copied, up to its
  first NUL and never past its end; borrowing static text is explicit (`NanoLogLine::string_literal_t`). A text field
  was written NUL-terminated and read up to its first NUL, so a `std::string` holding one cut the record and the rest
  of its bytes were decoded as type tags; a field is now its 32-bit length and its bytes, written out whole (one
  `write`, no longer a byte at a time). `NonGuaranteedLogger(mb)`'s ring of `mb * 4096` items was computed in 32 bits
  and wrapped to an empty ring at 1048576 MB, whose writer thread computed `index % 0` (SIGFPE on x86-64); the
  capacity is computed on 64 bits, and a ring its 32-bit indices cannot count is refused with `std::length_error`
  before its slots are allocated or its writer started. qb's own logger is a `GuaranteedLogger`. Pinned by
  `tests/io/unit/core/nanolog-record.cpp` (new, `qb-io-test-unit-nanolog-record`, a private compile of nanolog.cpp as
  `guaranteed-logger-buffer` is).
- **`qb::uuid`'s inserter writes the identifier whatever the stream's format, and UUIDv5 hashes long names as SHA-1
  does (Huly QB-382, QB-383).** `operator<<` wrote each byte with `std::hex`, fill `'0'` and `setw(2)` but kept the
  caller's adjustfield and showbase: on a `std::left` stream the byte `0x04` came out as `"40"` -- the text named
  another identifier -- `showbase` printed `0x` prefixes, and the fill `'0'` stayed set after the insertion. The
  canonical text is now built first and inserted as ONE formatted string: flags and fill are left as they were,
  `width()` pads the whole identifier as for a `std::string` and is reset (the first byte's `setw(2)` replaced it), and
  `uppercase` still writes upper-case digits. `uuids::to_string` builds that text without a `std::stringstream`, so
  `std::hash<qb::uuid>`, which hashes it, no longer builds a stream per call -- an `io_handler` session table hashes
  one per lookup. The SHA-1 behind `uuid_name_generator` wrote four zero bytes and then the low 32 bits of the
  message's bit length: from 2^29 bytes hashed -- namespace and name together reaching 512 MiB -- the length wrapped
  and the digest, hence the UUID, was another message's; the length is now written on 64 bits, from a 64-bit byte
  count. Pinned by `tests/io/unit/core/uuid-codec.cpp` (new, `qb-io-test-unit-uuid-codec`): every stream format
  against the canonical text and its parse, the state left behind, FIPS 180 and RFC 9562 known answers, and SHA-1
  on both sides of 2^29 bytes (in optimised builds, see the source).
- **`qb::io::uri` is a value: copies and moves keep the query map, an assigned text is classified afresh, and a
  bracketed host takes only a port (Huly QB-350, QB-351, QB-352).** The copy and the move parsed the source text again,
  so every edit made through the mutable `queries()` -- qbm-http's request validator sanitizes `Request::uri()` that
  way -- was lost at the next copy or move of the request. They now carry the components, `is_valid()`, `af()` and
  the map as they are, each view re-pointed at the copy's own text (a short text, which `std::string` keeps in its own
  buffer and a move copies, included); a moved-from uri is a default-constructed one, and neither parses any more.
  Assigning a string kept the family the previous text left -- `parse()` reads it to know whether the text said
  `unix` -- so a uri that once held `unix://...` stayed `AF_UNIX`, and routed to a socket path, after
  `u = "tcp://127.0.0.1:80"`; the text is now classified from `AF_INET`, as a uri constructed from it is. After `]` the
  parser dropped any text that was not `:port`: `http://[::1]junk/` was a valid uri of host `::1`, and is now invalid
  (RFC 3986 3.2.2). Pinned by `UriParse.AssignedTextIsClassifiedLikeAFreshUriOfIt`,
  `UriParse.CopiesAndMovesKeepTheEditedQueryMap` and `UriParse.ABracketedHostEndsTheAuthorityOrIsFollowedByAPort` in
  `tests/io/unit/core/uri-parse.cpp`.
- **`icase_unordered_map` / `icase_map` erase a `const std::string` key through its folded form (Huly QB-279).**
  The wrapper imported the base map's whole `erase` set to expose the position forms, and with it the base's
  `erase(const key_type &)`: for a `const std::string` lvalue that non-template tied with the folding template
  and won, so the key was looked up unfolded in folded storage and nothing was erased -- qbm-http's
  `Headers::remove_header` and `CookieJar::remove` kept the entry whenever the name passed had an upper-case letter. The key
  form is now the folding template alone, constrained to keys the trait converts, and the position and range forms
  are spelled out over `const_iterator`; `erase(iterator)` on `icase_unordered_map`, which did not compile, now
  does. Every other key form folded already and is unchanged.
- **Same-core raw sends use the core's stable local pipe directly.** `reply` and `forward`
  no longer repeat the destination lookup before reserving their local copy, avoiding the memory
  dependency replay isolated during activation-pack profiling (Huly QB-985). Event ownership,
  ordering, cross-core fallback and transport metrics are unchanged.
- **An activation result now reflects the ID resolved when the waiter resumes (Huly QB-263, QB-363).**
  `ActorHandle::ready_async` copies the target ID before its lazy coroutine starts and re-resolves it after the
  activation waiter reports success; destroying the handle while it waits cannot leave a coroutine reading it.
  This checks current liveness at the ID, not a separate actor incarnation.
  A cancelled or expired activation remains failed even if its `onInit()` later returns `true`.
- **Actor startup and activation honor the promised identity and deadline (Huly QB-265, QB-362).**
  A core reserves all pre-start ordinary actor IDs before any factory runs, so a child created reentrantly through
  `addRefActor` cannot take a later factory's ID. A child initialized during a constructor is skipped by the
  startup init sweep. When the core parks, either its mailbox or its I/O loop wait is capped by the nearest
  activation deadline as well as any request deadline.
- **Cancellation and failed admission release their registrations at the right boundary (Huly QB-264, QB-267,
  QB-842).** On a synchronous runtime `onInit()` failure, the actor scope is cancelled before its temporary
  actor is destroyed. `ScopedCoroContext::child_token()` links to the parent with an internal hook that detaches when the child is
  cancelled or destroyed; public cancellation hooks fire before child propagation. A cancellable task now
  constructs a completed value in its result slot, so a movable but non-assignable result works. QB-264 remains
  partial: the SID consumed by a failed ordinary constructor stays quarantined because an already-queued event
  may still name it.
- **`ActorHandle::get() const` only reads the registry (Huly QB-266).** It revalidates the ID on the owning core
  and does not write through `const` to refresh the reserved pointer field.

- **Custom protocol guides show complete, bounded frame inspection (Huly QB-472, QB-473, QB-752).**
  Chat and broker examples now wait for the whole frame, reject invalid headers and lengths
  before allocating, and close on protocol errors. Their guide snippets match that behavior
  and state that the bounded `onMessage() noexcept` can still terminate on memory exhaustion.
- **`qb-docs` now generates its published HTML without an incomplete LaTeX side output (Huly QB-1022).**
  The unused PDF path required `mmdc` and `epstopdf`, emitted Mermaid errors, and still returned success;
  the obsolete `DOT_MULTI_TARGETS` setting is removed.
- **Build, migration and coroutine guides now match the shipped contracts (Huly QB-423, QB-426,
  QB-427, QB-471, QB-478).** Module source tests use a qb source superbuild, not an installed qb;
  `callback` does not move blocking work off a core; detached work needs the same core kept alive
  through completion; migrated event payloads avoid the reserved routing field `id`; and direct
  `<qb/core/VirtualCore.h>` consumers have the actor member-template bodies.
- **Doxygen now documents the configured feature profile (Huly QB-425).** Its
  preprocessor receives the numeric qb compiler definitions, so SSL-gated crypto
  declarations appear when SSL is available and stay absent in no-SSL builds.
- **Transport and integration examples now carry the state their APIs require (Huly QB-332, QB-469, QB-470,
  QB-474).** QUIC routing uses a numeric address while preserving the TLS hostname, the file-pipeline alternative
  stores requester correlation explicitly, the TCP server declares its retained URI and registers its kill handler,
  and raw TLS adoption distinguishes ownership, connect-time verification mode and callback retention.
- **Reference contracts now distinguish ABI axes, relocation guarantees, raw key types, callback categories,
  TLS-pool teardown and TCP EOF (Huly QB-422, QB-428, QB-429, QB-476, QB-477, QB-889).** The fingerprint no longer
  claims feature gates it does not encode; `growable_ring` documents its basic guarantee for throwing move-only
  elements; byte-key factories have their vector return types; lifecycle callback signatures match rvalue
  detection; TLS freelists document their RAII drain and late-delete fallback; and TCP close is `-1` with error zero.
- **Actor lifecycle and ownership recipes no longer promise observations or transfers the runtime does not provide
  (Huly QB-421, QB-445, QB-446, QB-466, QB-467, QB-468, QB-475).** The overview distinguishes synchronous startup errors
  from later activation failure, delayed callbacks no longer dereference a possibly destroyed actor as a guard,
  `kill()` stops subsequent handler dispatch while deferring destruction, event fanout constructs independent owning
  events, graceful-drain examples register their `KillEvent`, timeout
  arbitration clears success state exactly once, and transport shutdown distinguishes abort from drain completion.
- **Coroutine documentation now matches scheduling, detached-result and channel-close contracts (Huly QB-307,
  QB-424, QB-447, QB-885).** The scatter/gather example starts lazy tasks with `when_all`, the Doxygen quick start
  consumes a `task<int>` inside a spawned `task<void>` wrapper, `shared_task` is described as scheduled by its
  factory, and the `select` example checks `closed` before casting its empty value.

- **Embedded codec gates see the features qb actually built (Huly QB-875).**
  `add_subdirectory(qb)` now exports resolved `QB_HAS_ZSTD` and `QB_HAS_BROTLI`
  beside the other `QB_HAS_*` flags. A parent calling `qb_add_executable`,
  `qb_add_test`, or `qb_add_benchmark` with `REQUIRES zstd` or `brotli` no longer
  omits a target when that codec is enabled; disabled codecs still omit it.
- **Shipped API documentation guard ignores C++ comments and literals (Huly QB-561, QB-562).**
  A retired name left only in a comment cannot satisfy a public API claim, and every
  citation on a line is checked even when an earlier one matches.
- **Native QUIC batches read-triggered packet generation (Huly QB-988).**
  The endpoint's existing packet drain generates pending transport output after its UDP receive batch,
  avoiding an additional writer pass after every received datagram. `wants_write()` keeps handshake
  and control work visible to direct drivers, and a consumed attempt clears its pending flag even
  when the SDK produces no packet. Receive callbacks and stream-count credit updates remain immediate;
  sent-byte and sent-packet counters advance when packets are generated.

- **The router benchmark observes its complete probe result (Huly QB-431).**
  On GCC 14 x86, a mutable scalar-subfield `DoNotOptimize` barrier could make the
  checksum guard read an uninitialized temporary after the result was returned.
  The aggregate barrier preserves the exact FIFO checksum and count checks;
  event production, mailbox work, handlers and the timed observation are unchanged.

- **An engine no longer writes a mailbox ring for every pair of cores before its first event (Huly QB-203).** Every
  core's mailbox held a ring per core and value-initialised all of them in `Main::start()`: N x N rings of 66 176
  bytes, every page written -- 4.1 MiB resident on 8 cores, 263 MiB on 64, 1.02 GiB on 128 (qb-vs-others'
  `pipe-footprint` probe on 3.2, Linux and Windows alike), committed and resident before any event, almost all of it
  for pairs of cores that never talk. The mailbox is now an `mpsc::block_ringbuffer` (under Added): it still builds
  every ring in `start()`, in one block per mailbox at the stride the vector had, but without its slot array -- its
  lock and index lines, a page per ring (two for the one ring in eight whose header straddles a page), 18 MiB at 64
  cores and 72 MiB at 128 -- and its producers and consumer read the rings as they did. A ring's slot pages become the
  process's as events land. An idle 64-core engine now grows the process by 22 MiB where it grew by 262 MiB
  (`qb-core-test-system-mailbox-footprint`, Linux, g++-14). On a kernel whose transparent huge pages are `always`, the
  pages written every 66 176 bytes of a mailbox's block may each be backed by a 2 MiB page, and the block is then
  resident nearly whole, as in 3.2; `madvise` and `never` keep the page per ring. On Windows, where a committed
  mapping commits every page of it, written or not, a mailbox's block is reserved: its rings' header pages are
  committed and each ring is built closed, and the first event a core sends to that mailbox commits that ring's slots
  -- at rest a 64-core engine commits the 18 MiB of headers and reserves 271 MB of address space (1.1 GB at 128); a
  refused commit terminates the process, as an allocation failure on the `noexcept` send path does. A full mesh still
  writes every ring it uses, as events land. `start()` writes a page where it wrote a ring: the restart witness counts
  322 page faults in a 16-core engine's first `start()` against 4 177 for the value-initialised mailbox
  (`qb-core-test-system-engine-restart-mailboxes`). The blocks are `region_cache` regions (QB-1012, below), so an
  engine started after another builds its mailboxes in pages the first left mapped -- on Windows with what the first
  committed in them -- each core's mailbox in its own block again: the mailboxes go back to the cache in the exact
  reverse of the order they were built in, the cache lending the region of a size it took back last first, and a block
  holds its rings at fixed offsets, so they sit where they sat. A block that changed cores brought a ring that had
  been its first owner's own index, never written, 16 pages a mailbox: given back in build order, the witness's second
  16-core engine faulted 248 pages; given back in reverse, 25, and the witness now bounds it at three a core. The
  engine's shared objects also sit where 3.2's did: the death watch's watcher bits are an allocation of their own
  rather than 8 KiB inside `SharedCoreCommunication`, whose growth had moved the mailboxes on the heap, where qvo
  ping-pong 1c read 2-3 % past its spread on WSL2 with its instructions unchanged (callgrind: 580 per round trip on
  both sides). A stop no longer tells the cores that did not ask: once one watch had crossed cores, every core that
  stopped sent a notice to every core still running -- on Windows committing a ring's slots for every pair that never
  talked -- and a stopping core now tells only the cores that watched one of its actors
  (`qb-core-test-system-death-watch`, which counts what a core that never talked takes in). The footprint witness
  reads the process's own resident set (and, on Windows, its private commit) across the start of a 64-core engine --
  after a warm-up engine, whose cached regions `region_cache::trim()` hands back first -- and bounds the growth by a
  page per ring and eight rings per core, against the sixty-four whole rings per core the eager mailbox wrote;
  `qb-core-test-unit-mpsc-block-ring` reads, on Windows, the pages a mailbox's block has committed: its rings' headers
  at rest, and a ring's slots more once its producer writes.
- **qb builds without SSL on a host that has no OpenSSL headers, and the TLS headers say why they refuse such a
  build (Huly QB-1015).** `tests/io/system/async/async-io-plan-contracts.cpp` included
  `<qb/io/transport/saccept.h>` outside its `#ifdef QB_HAS_SSL`, and that header reaches `<openssl/ssl.h>`: a
  `QB_WITH_SSL=OFF` build -- or one whose OpenSSL was not found, the default on a Windows host without it -- stopped
  at `C1083: Cannot open include file: 'openssl/ssl.h'`. Linux never showed it, its OpenSSL headers being installed
  even when qb does not use them. The include moved under the guard its TLS cases already had. The sweep of the
  class -- every TU of an SSL-off configure and every qb header included alone, preprocessed with the build's own
  flags and searched for `openssl/` -- found no other TU, and five headers that reached `<openssl/ssl.h>` whatever
  the configuration: `qb/io/tcp/ssl/context.h`, `socket.h`, `listener.h`, `qb/io/transport/stcp.h` and
  `saccept.h`. They reach it now through `qb/io/tcp/ssl/openssl_required.h`, which `#error`s without `QB_HAS_SSL`,
  the way `crypto_jwt.h` already did: on a host with the OpenSSL headers an SSL-off TU that included one of them
  used to compile against TLS code qb never built. Every other includer is already guarded: qbm-http, qbm-pgsql
  and qbm-redis include them under `QB_HAS_SSL`, and the two TLS examples are `REQUIRES ssl`.
- **An actor built on a core with no id left is refused before its `onInit()` runs (Huly QB-1014).** Once every id
  of a core was taken, `Actor::Actor()` drew `NotFound` and `appendActor` still drove the actor's `onInit()` before
  refusing it: the coroutine of an actor the core then destroyed ran, and when it suspended its frame stayed parked in
  the core's activations under `NotFound` until the core's teardown. `addRefActor` now returns an invalid handle
  without constructing the actor when the pool is spent, and `appendActor` refuses an id-less actor before its
  `onInit()` (the case of a base class, constructed before `qb::Actor`, that takes the last ids). Pinned by
  `AddReferencedActor.ASpentIdPoolRefusesTheActorBeforeItsOnInitRuns`.
- **A service reserved from another global's initialiser gets its id: no reader of a service id loads
  `ServiceIndex` any more (Huly QB-1007).** `ServiceActor<Tag>::ServiceIndex` is 0 until its dynamic initialiser has
  run, and C++ leaves that initialiser unordered against every other static. `CoreInitializer::addActor`,
  `VirtualCore::addReferencedActor`, `VirtualCore::getService` and the `ServiceActor` constructor read it directly,
  so an `addActor<Service>` run from another global's initialiser before it got `NotFound` on core 0 and, on any
  other core, an id designating nothing. All four now read the id through `Actor::registerIndex<Tag>()`, as
  `getServiceId<Tag>()` already did. Its fast path is the plain load of `ServiceIndex` the four always paid, taken
  once that member is non-zero; until then a constant-initialised per-tag slot, filled under the registry mutex,
  answers. None of the four is on an event path. `ServiceIndex` stays: its initialiser is what registers the tag at
  static initialisation. Pinned by `qb-core-test-system-service-registration`.
- **A service tag first named from a running actor no longer takes an ordinary actor's id (Huly QB-1007).** A tag
  named only through `getServiceId<Tag>()` registered at its first call; from inside a running actor that drew the
  id the core's pool had given its first ordinary actor, so events sent to the "service" reached that actor.
  `registerIndex<Tag>()` now reads `ServiceIndex`, which instantiates it, so every tag the program names registers
  at static initialisation, below every pool.

- **Long unknown URI schemes avoid a full default-port table scan (Huly QB-919).**
  A bound computed once from the actual table skips impossible case-folded lookups.
  Known schemes retain their spelling and case-insensitive ports; explicit ports and
  future registered keys longer than the stack folding buffer remain supported.

- **`thread_arena` keeps a thread's first chunk for the next thread instead of freeing it at thread exit.**
  The 64 KiB chunk of an exited core thread now waits on a process-wide spare list (`thread_arena::spare()`)
  and the next thread's first refill takes it, warm, before asking `::operator new`. Freeing it was a 64 KiB
  `free()` of the chunk right below the arena's top once the engine's buffers were gone: the merged top crossed
  glibc's dynamic trim threshold and every core-thread exit released 4 MB of the arena with
  `madvise(MADV_DONTNEED)`, which the next engine on that thread re-faulted page by page while creating its
  actors. Measured on qb-vs-others `savina/fork-join-create` at one core (WSL2 g++-14, three physical copies,
  seeded order): 61.2 -> 76.5 ns per actor between v3.2.1 and the 3.3 candidate at 40 000 live actors, level at
  1 000, +7 200 minor faults per 11 engines, instruction count and simulated cache misses unchanged; the first
  bad commit by bisection is the one whose removal of a 16-byte thread-local moved that chunk next to the top,
  and v3.2.1 sat 7.9 KB under the threshold. With the spare list the cell and the fault count return to v3.2.1's.
- **A stopping engine's core threads no longer stall on the spare list's lock under ThreadSanitizer (Huly QB-1009
  follow-up).** The list above is taken at every core thread's start and given back at its exit, so an engine that
  stops brings all its core threads to one lock at once, and the lock was a bare `test_and_set` loop: each waiter held
  the line exclusive, and under ThreadSanitizer, whose atomic read-modify-writes go through a sync object of their
  own, the holder's `clear()` queued behind them. `qb-core-test-system-mailbox-footprint` (sanitize-thread, 64 cores)
  stalled once for 18 minutes in a gate run on a loaded host; under gdb, which slows every thread's start and exit, 4
  of 5 runs of 40 repetitions stalled (98 of 200 repetitions done, 150 s a run), 50 of the 64 threads in the loop. The
  lock is now test-and-test-and-set with the pause hint, the shape of `qb::lockfree::SpinLock`: a waiter spins on a
  relaxed read and retries the exchange only once the flag reads clear -- 0 of 5 runs stalled under gdb and 200 of 200
  repetitions passed with and without it. Cold path only, once per thread start and exit.
- **An engine started after another one in the same process builds its per-core buffers in memory the first left
  mapped (Huly QB-1012).** What a core builds that grows with the engine -- the router's handler table of each event
  type (65 536 slots of 32 bytes once the actor ids pass 32 768), the actor registry, the kill queues, the callback
  list, the broadcast snapshots -- with its receive buffer and the engine's mailbox rings, lived in `malloc`, so glibc
  decided at every engine stop whether the next engine would fault them in again. Above the `mmap` threshold a block
  was unmapped when freed, and that free raised the threshold, and the trim threshold to twice it, for the whole
  process; below it the blocks were freed into the core thread's arena, whose top glibc gives back with
  `madvise(MADV_DONTNEED)` once a free merges it past the trim threshold. The fix above kept one 64 KiB chunk from
  pushing a 4 MB top over its threshold, 38 KB under it; a second event type or a larger population pushes it over
  again, and every engine after the first re-faulted its tables page by page inside its first window. They are
  `region_cache` regions now (under Added), with one policy: a buffer a container outgrows is unmapped at once, so a
  running engine holds no doubling ladder; the final buffers of an engine that stops stay mapped; the next engine's
  containers grow straight into them -- each takes the largest cached region it can use -- until
  `region_cache::trim()`. qb sets none of glibc's thresholds (`mallopt` is process-wide, turns the dynamic adjustment
  off for every allocation and overrides the program's own choice), and the engine's buffers no longer move them.
  Pinned by `qb-core-test-system-engine-restart-faults` (one core, 40 000 actors on eight event types: the page faults
  of every engine after the first) and `qb-core-test-system-engine-restart-mailboxes` (16 cores whose pairs all talk:
  the faults a second engine's rings cost on the threads that write them, `Main::start()`'s and the senders'), counts
  rather than times, and by `ActorArena.AnEngineCachesNothingWhileItRunsAndTheNextOneMapsNothing`. The io loop's and
  the coroutines' per-thread storage still goes back to `malloc` at thread exit. Measured on 2026-10-12 (one core,
  40 000 actors on eight event types, WSL2 g++-14 / Windows MSVC): a running engine holds what the control holds (23.5
  against 23.7 MiB; 20.8 against 20.9); an engine started after another takes 90 page faults instead of 3 455 and 4.4
  instead of 8.0 ms (200 instead of 5 455, 6.6 instead of 10.1 ms); a process whose only engine stopped holds its
  final buffers until `trim()` (9.3 MiB after it, against the control's 10.5); qb-vs-others `fork-join-create` -4.7 %
  (1c) and -5.0 % (2c) on WSL2, -20.0 % and -23.1 % on Windows, `fib` -21.8 % and -17.8 %, three physical copies a
  side.

- **ABI documentation distinguishes the C++20/23 `expected` implementations (Huly QB-286).** A successful
  fingerprint probe does not establish identical layouts. The `expected` selector is not fingerprinted;
  Redis constructs its result in caller-side templates and isolates the parser's inline result symbols.

- **Copies of `dedup_map` own their LRU index (Huly QB-296).** A copied cache previously
  retained iterators into the source cache's list. Looking up or replacing a key in the copy
  could mutate the source, corrupt the LRU order or dereference freed nodes after the source
  was destroyed. Copy construction rebuilds the index; copy assignment prepares the complete
  replacement before changing the destination. Copy assignment is rejected at compile time for
  key hash types whose index swap may throw; copy construction still works for copyable keys.
  Moves retain the existing node transfer.
- **`with_deadline` owns a temporary operation before its returned task is awaited (Huly QB-270).**
  Its `task<T>&&` parameter formerly remained a reference in a lazy coroutine frame; storing or
  returning the wrapper destroyed the temporary operation at the end of the call expression.
  An eager factory now moves it into an owning coroutine frame while preserving the public
  signature and the absolute deadline. Stored value, void, exception, timeout and cancellation
  paths are covered in `deadline-combinator.cpp`.
- **An abnormal core exit now tears down its actors and queued events before withdrawing their context (Huly QB-260).**
  A failed startup or throwing loop callback could destroy surviving actors after their thread-local core pointer
  was cleared, and release raw event storage without destroying owned payloads. Terminal teardown now cancels
  coroutine scopes, destroys suspended init frames, removes actors through the normal lifecycle path, disposes
  pending pipes, then publishes the stopped core. Actor destructors retain `getIndex()` and death watches cannot
  report `core_stopped` before a watched destructor finishes. Once teardown begins, `addRefActor` refuses new
  children before construction, so cancellation hooks, stashed payload destructors and coroutine frame
  destructors cannot re-enter a dying actor registry or scheduler.
  The thread's coroutine scheduler is recycled at teardown -- every frame destroyed, its storage
  kept -- rather than deleted, so the next engine on the same thread (`start(false)`) inherits no
  frame and regrows no table; deleting and re-creating it measured spawn-1000 +6.9 % on g++-14.
- **A throwing routed event handler now stops only its `VirtualCore` and reports through `Main::hasError()` (Huly QB-262).**
  Custom, default and death-watch handlers, including activation replay and broadcasts, previously crossed a
  `noexcept` trampoline and terminated the process. The faulting event is disposed as the exception leaves
  the router, and the rest of an already-dequeued batch exactly once, at the core's teardown.
  SPSC copy-out `dequeue` retains `noexcept` for a non-throwing callback and propagates a throwing callback's
  exception after publishing its read index; this avoids a new branch on ordinary core dispatch.
  None of it costs the dispatch path: an event the core is done with -- disposed, stashed for an
  activating actor, replied or forwarded -- carries `alive`, so an interrupted batch stays where it
  is and the core's teardown walks it, destroying only what is not retired. No try block or guard
  sits on the receive loop or in the router's `route()`, which MSVC does not inline when it holds
  one; the first form of this fix measured TinyEvent 1-core +12.9 % and pipeline 1-core +5.1 % on
  MSVC 19.51 against 3.2.x, and the dispatch is now level or faster on MSVC and g++-14.
- **Activation deadline cancellation tolerates children added by a cancellation hook (Huly QB-968).**
  The activation map is now scanned by snapshotted actor ids and each entry is re-found before it is read:
  a hook that adds a child with suspended `onInit()` cannot invalidate a live map iterator.
- **A rejected duplicate service cannot replace the live service's event subscription (Huly QB-261).**
  Runtime `addRefActor<Service>()` checks the occupied or in-construction service ID before constructing another instance.
  A constructor that registers a custom event therefore cannot leave the router pointing at the
  destroyed duplicate; the existing service keeps receiving its events. If a constructor throws
  after registering events, a loop callback or a death watch, the partial registrations and
  pending self-kill are removed. An ordinary actor constructor that throws receives the same
  cleanup; its ID remains reserved so already queued events cannot hit a replacement.
- **A first actor's `onInit()` now resumes after an immediate qb-io await (Huly QB-271).**
  `sleep(0)`, a negative sleep and a callback completed inline queue their continuation on the
  scheduler that the actor loop drains, instead of an orphaned thread-local fallback: the first
  coroutine that needs a scheduler binds the LOOP's, on a cold out-of-line path
  (`CoroutineScheduler::current()`, `schedule_via_current()`, `enqueue_for_later_via_current()`,
  `defer_frame_destruction()`). A core whose actors never suspend has no scheduler, so its loop
  pass asks none for work; binding one before every init resume, the first form of this fix, gave
  every core one and cost pipeline 1-core +2.6 % on g++-14. The thread-local that owned the
  fallback, `CoroutineScheduler::owned_current_`, and its deleter are gone with it.
- **GuaranteedLogger's final record no longer races destruction of its Buffer (Huly QB-341).**
  A producer counted completion after publishing the final ready slot, so the consumer could
  retire and free the 32,768-record Buffer before that producer touched its counter. Completion
  now precedes the ready publication, which is the producer's last access to that Buffer. A
  deterministic ASan test catches the former use-after-free; rollover, a delayed earlier
  producer and concurrent producers verify the guaranteed delivery contract.
- **A QUIC read-side stop or peer reset keeps the other half's unacknowledged output alive (Huly QB-328).**
  The native backend no longer discards queued and in-flight write buffers when only reception ends;
  ngtcp2 may still need them for retransmission until ACK or full stream close. A direct two-peer
  witness drops the first packet: the open-read control retransmitted all 512 bytes, while the
  stopped-read path returned corrupted bytes before this fix. Full write shutdown still discards TX.
- **A pre-loop `Main::start()` failure joins its workers before releasing their resources (Huly QB-259).**
  The startup error flag used to let `start(true)` return while a worker was still tearing down; `_is_running`
  became false, so `~Main()` skipped its explicit join and member destruction freed shared mailboxes before the
  worker threads' automatic joins. The startup-failure branch now joins every worker before allowing reconfiguration,
  destruction or another start. An exception after the startup barrier uses a distinct internal error marker:
  `hasError()` still reports it, while `start()` leaves other live cores for the caller to stop. The existing
  `main-lifecycle` suite gates a failed actor destructor and a post-barrier throw with a live peer; both caught the
  prior behavior before the fix.
- **Mixed-case URI schemes resolve their implicit service port (Huly QB-919).** `qb::io::uri`
  keeps the original scheme bytes in `source()` and `scheme()`, while matching the default-port
  table without ASCII case: `hTtP://host/` yields 80 and `HtTpS://host/` yields 443 instead of 0.
  Explicit ports still win; a scheme with no registered default still reports no port. The
  lowercase lookup is unchanged, and the rare mixed-case fallback uses no allocation.
- **Peer-initiated QUIC streams return their concurrency slot when they close (Huly QB-934).** For a
  bidirectional or unidirectional stream delivered through ngtcp2's `stream_open` callback, the native backend
  marks it and extends `MAX_STREAMS` for that direction on close. Ngtcp2 renews implicitly opened streams
  itself, so those receive no second grant; locally initiated closes do not grant the peer a slot.
- **A QUIC endpoint reconnect rearms its UDP watcher on the new socket (Huly QB-930).** After `close()`
  stops the existing watcher and closes the socket, a later `connect()` rebinds that watcher to the newly
  opened descriptor and starts it, so the event loop can receive packets for the new attempt. If the endpoint
  created its native backend, `connect()` or `listen()` also refreshes that backend after close; a backend
  supplied by the caller remains under the caller's control.

- **A zlib decompressor called with no input hands back what it was still holding (Huly QB-464).** A decompress call
  with an empty input returned at once, so output that an earlier call had no room for -- a match copy cut by a full
  window -- stayed inside inflate until more input came, and a caller whose input was all consumed could never get it.
  An empty call now runs inflate, which returns the pending bytes or, with nothing pending, nothing. Found with
  qbm-http's truncated bodies (its CHANGELOG); caught by the provider contract with that early return planted back.

- **A typed TLS callback that throws no longer terminates the process (Huly QB-83).** `Context::on_verify`,
  `on_sni` and `on_keylog` were called from OpenSSL's C code with nothing between the user's `std::function` and
  those frames: an exception crossed them, reached qb's `noexcept` handshake and `std::terminate` ended the process
  (measured: exit code 3 on MSVC, with each `catch` removed in turn). Each trampoline now catches and fails closed --
  a verify that throws rejects the handshake, an SNI router that throws aborts it (`internal_error`), a keylog
  line is lost -- and the new OCSP callbacks are held to the same rule (a check that throws rejects, a stapler
  that throws staples nothing). A user can reach it with any callback that throws.

- **`qb::Supervisor` no longer kills an unrelated actor after it gives up on a child (Huly QB-51).** Past its
  restart-intensity cap the supervisor escalated and kept the dead child's id in its slot. Ids are reused -- the next
  actor spawned on the core typically took that one -- and the supervisor's teardown, a `KillEvent` to every child it
  remembered, killed that actor; a sibling's restart would have too. Found by `examples/04-patterns/02-supervisor`, the
  next phase's supervisor being the actor killed; present since `qb::Supervisor` shipped in 3.0, reproduced on the
  tree before this change. A slot given up on now holds no child -- `child(slot)` answers an invalid id -- and in
  watch mode its child is unwatched, whose late `DownEvent` would otherwise have escalated a second time. Pinned by
  `AGivenUpSlotHoldsNoStaleIdCooperative` and `...InWatchMode`, both failing without the fix. A child that dies
  silently in cooperative mode still leaves its id behind, which the watch mode closes.
- **The stash of an actor killed in the pass its asynchronous `onInit()` completed is destroyed (Huly QB-163).** An
  `ask` reply resumes the init inline, inside the receive, so the frame can be done before the pump of the next pass
  finalises the activation; a `KillEvent` right behind the reply then reached the reap first, and `removeActor` erased
  the activation -- and the events stashed for it -- without running one destructor: every early event leaked its
  payload. They are disposed and reported as `init_failed` dead letters, like on every other failed-activation path.
- **A shutdown could be lost to a signal raised right after it (Huly QB-65).** The engine kept ONE
  pending-signal slot: `Main::stop()` and the process signal handler both overwrote it, and each
  core delivered only the signum it held at its next pass. A `SIGTERM` (or a `stop()`) followed,
  before that pass, by a signal the program had registered itself -- a `SIGHUP` reload, a `SIGUSR1`
  stats dump, both the documented uses of `registerSignal` -- reached every actor as the
  non-terminal signal alone, and the engine kept running until the supervisor escalated to
  `SIGKILL`. Each signal number now has its own generation, bumped by the handler (and by `stop()`
  for `SIGINT`); a core delivers one `SignalEvent` per signal raised since its last pass, in
  ascending signum order, so the terminal one is never hidden. Repeats of the same signal between
  two passes still coalesce into one event, as POSIX standard signals do. The pass got lighter:
  `stop()`, the signals and `~Main`'s stop request now all advance one global generation, so a
  core reads ONE value per pass where it read the pending slot and polled the stop token; and it no
  longer re-enters the signal branch on every pass for the rest of a run after its first signal,
  which the old slot (never cleared) made it do.
- **`qb::io::transport::file::write()` writes (Huly QB-82).** The class overrode `write()` with a
  placeholder that returned `0` and wrote nothing, hiding the working `stream<sys::file>::write()` it
  inherits: a caller that published bytes and wrote them got a success-shaped `0` and an unchanged
  file. The override is gone; `write()` commits `out()` through the descriptor's ordinary blocking
  `write`, as `read()` already did through `read`, and returns the byte count (negative on error).
- **The 16-bit event/service type-id space can no longer wrap onto the framework's own ids (Huly
  QB-60).** `TypeId` is `uint16_t`, and a 65536th distinct registered type wrapped the counter onto
  `0` (the 'unregistered' sentinel), the next onto `1` -- `qb::KillEvent`, whose handler then
  received the aliased user event -- with no diagnostic. Registration now checks the counter under
  its lock and, when the space is exhausted, prints which type could not be registered and aborts.
  The check runs once per type, never on the event path.
- **The file watchers' docs no longer say `ev::stat` is never inotify (Huly QB-204).** On Linux qev's
  `ev_stat` adds an inotify watch: for a path on a filesystem libev knows to be local a change wakes the
  loop at once and the `interval` argument is unused; on any other Linux filesystem inotify catches local
  writes and the path is also `stat()`ed every `interval`; macOS and Windows poll. The event is two
  `stat`s everywhere. `readme/3_qb_io/gaps.md` (its section is now "File I/O is watched metadata plus a
  blocking read"), `async_system.md`, `async_in_actors.md`, the `file_watcher` / `directory_watcher`
  parameter docs (which also named a parameter `ts` that is `interval`) and the API sheet say so.
- **`io<>::start()` no longer drops what was published before it (Huly QB-202).** `publish()` asks for `EV_WRITE`
  on a watcher that is not running yet, and `start()` armed `EV_READ` alone over it, so the bytes waited for the
  next `publish()`: a command a reconnecting client re-issued during the disconnect never left. `start()` now arms
  writing at once when `out()` already holds data; a `start()` with nothing to write is unchanged.
- **`qb::has_own_on` sees a private handler whose class befriends the detector (Huly QB-252).** The acceptor and
  `tcp::server` route `event::disconnected` to their derived class through it, and it ran in a `qb::detail`
  function no friend declaration reaches: a private `on(event::disconnected&&)` was reported absent even with
  `friend struct has_method_on<Self, void, Evt>;` -- the declaration that makes `qb::has_on` see it. The acceptor
  then threw "Acceptor has been disconnected"; the event loop contains a handler's exception, and this one left
  `dispose()` before it stopped the watcher, so the listening socket stayed armed on a disposed acceptor and a client
  waiting in the backlog made every loop pass dispatch it. `has_own_on` now reads the same `has_method_on` struct as
  `qb::has_on`: one friend declaration serves both. `qb/utility/type_traits.h` also includes the `<string>` it uses.
- **A loop pass nested inside a coroutine drain no longer aborts a debug build (Huly QB-253).** Library code that
  drains the event loop from a coroutine body -- qbm-redis's `Redis::await()`, qbm-pgsql's `Transaction::await()`
  and, until this release, its `disconnect()` -- calls `listener::current.run()` while
  `CoroutineScheduler::run_ready()` is on the stack, and `run()` ends by calling `run_ready()` again, whose
  re-entrancy guard asserted in a debug build and returned `0` in release. A nested `run_ready()` now returns `0` by
  definition: the pass runs its watchers and deferred callbacks and leaves the coroutines it made ready to the
  enclosing drain, which resumes them once the running coroutine yields -- what release did. The blocking pumps
  (`run_sync`, `run_for`, `async::run` and its siblings) still refuse that context, earlier, with a
  `std::logic_error`. Release code is unchanged: the test sits in the scheduler rather than in `listener::run()`
  because a condition there, inlined into `VirtualCore::__workflow__`, reshaped the hot loop and cost the pure
  actor pass 3 % (measured). Pinned by `NestedListenerPassLeavesCoroutinesToTheEnclosingDrain`.
- **An io object's teardown completes when one of its hooks throws (Huly QB-256).** `dispose()` -- in `input<>`,
  `output<>`, `io<>` and `buffered_io<>` -- runs the derived class's `on(event::disconnected&&)`, then stops a
  standalone object's watcher or hands a session back to its server, and fires `on(event::dispose&&)`. A hook that
  threw skipped all of it. The listener contained the exception, so nothing crashed, and the object was left half
  torn down: a session stayed in its server's table for good, and a watcher stayed armed on a disposed io, so a
  readable socket -- a peer's EOF, a client waiting in an acceptor's backlog -- dispatched it on every loop pass while
  `dispose()` returned at once. From `disconnect_now()`, which is `noexcept`, the throw ended in `std::terminate`.
  Both hooks now run through `detail::run_teardown_hook` (`qb/io/async/teardown.h`), which contains and logs what
  they throw (WARN, with `what()`), and the teardown completes. The acceptor's fallback for a class with no
  `on(event::disconnected)` of its own threw `std::runtime_error("Acceptor has been disconnected")` -- exactly that
  path; it now logs a CRIT line, as `tcp::server`'s does.
- **The io bases' documentation named the lifecycle handlers `on(event::disconnected&)`, `on(event::eos&)`, ...**
  -- the non-const lvalue form, which never binds the rvalue those events are dispatched as, so a handler written
  from it is never called. They now read `on(event::X&&)`.
- **A lock taken by a `when_any` branch that loses in the same drain is no longer leaked (Huly QB-287).** A free
  `lock()`, `lock_read()` or `lock_write()` granted the lock, queued the coroutine and suspended; if its branch was
  then reclaimed before it resumed, the awaiter -- not "parked" on that path -- gave the grant back to nobody: the
  mutex stayed locked with no holder, a reader count leaked and kept every writer out, the write lock stuck. The
  free path is now synchronous (see Changed), so there is no window. The defensive "free" branches of the
  semaphore's `await_suspend`, unreachable since `await_ready` takes a free permit, carried the same hole and are
  gone. `MutexFreeLockIsTakenWithoutSuspendingSoNoReclaimCanLeakIt` and its read and write twins failed before.
- **Readers queued behind a waiting writer are admitted when that writer is reclaimed (Huly QB-288).** A reader
  arriving while a writer waits queues behind it; only `unlock_write()` admitted queued readers, so when the last
  waiting writer was reclaimed (a `when_any` loser) while readers held the lock, the readers behind it stayed parked
  for good. Retracting the last waiting writer now admits them; while another writer waits they stay behind it
  (`RwLockReadersQueuedBehindAReclaimedLastWriterAreAdmitted`, `RwLockWriterPriorityHoldsWhenOneOfTwoWaitingWritersIsReclaimed`).
- **A channel's buffer no longer outgrows its capacity, and a rendezvous channel never buffers (Huly QB-272).** A
  parked sender was only woken when room appeared, and delivered on resume: a `try_send` or another sender's fast
  path running in between took the freed slot -- the woken sender then buffered past the capacity, behind the
  newcomer -- or, on a capacity-0 channel, took the receiver that had woken it, and the sender buffered on a channel
  of capacity 0. Same for `send_for`. The wake now hands the value over (see Changed).
  `WokenSenderOwnsTheSlotItsWakeFreedSoANewcomerCannotTakeIt`, `TimedSenderWokenByAFreedSlotOwnsItToo` and
  `RendezvousSenderWokenByAReceiverHandsItsValueToThatReceiver` failed before.
- **`async::callback(fn, delay)` keeps its own copy of a named callable (Huly QB-972).** Given an lvalue, it
  instantiated `Timeout<F&>`, whose member is a reference to the caller's object: once that object was gone -- a
  local lambda, the usual case -- the timer fired through a dangling reference. The timer is now
  `Timeout<std::decay_t<F>>` and copies an lvalue (moves an rvalue); `Timeout` and `ScopedTimeout` refuse a
  reference type at compile time, and a move-only lvalue is rejected with a message saying to `std::move` it in;
  `std::ref(fn)` still shares one callable deliberately. Pinned by
  `CallbackDispatchTest.ScheduledCallbackOwnsACopyOfANamedCallable`.
- **`async::scoped_callback` accepts a named callable (Huly QB-295).** The factory forwarded an lvalue to a
  `ScopedTimeout` constructor that took only an rvalue of the decayed type, so `scoped_callback(fn, d)` with a named
  `fn` did not compile; both timers' constructors now take any argument the callable is constructible from.
- **`run_sync`, `with_retry`, `coro_with_timeout`, `parallel`, `parallel_map` and `capture_result` take a
  move-constructible, non-assignable result (Huly QB-290)** -- the lock and permit guards of `sync.h`, for one. Each
  parked the awaited value in an empty `std::optional` by assigning it, which requires an assignable type with
  nothing to assign over; they emplace it. Pinned together by
  `SiblingApiParity.EveryResultSlotTakesAMoveOnlyNonAssignableValue` (`run_sync(mtx.scoped_lock())` among them).
- **A self move-assignment of `task<T>` / `task<void>` is a no-op (Huly QB-360).** `t = std::move(t)` destroyed the
  task's frame and then kept the handle it had just freed, which the destructor destroyed again. The move-assignment
  now takes the new frame before releasing the old one (`std::unique_ptr::reset`'s order), which also empties a
  source living inside the released frame before that frame is freed. It adds no instruction: at `-O2`, 21 against
  22 with g++-14, 24 against 24 with clang-19.
- **Appending a view of a pipe to itself copies the bytes, not moved or freed memory (Huly QB-277).** `pipe<char>::put`
  of a `std::string_view`, a `char` range, a pointer and size, another `pipe` -- `p.put(p)` included -- `write()`, and
  `pipe<T>::put` / `recycle_back` / `recycle` read their source after `allocate_back()` had made room. When that room
  needed the slow path, the live bytes had moved: compacted to the front (the copy then read their old place, which the
  appended span overlaps -- ASan: `memcpy-param-overlap`) or into a new allocation with the old one freed (ASan:
  `heap-use-after-free`). A source inside the pipe is now re-pointed at the same bytes after the move
  (`base_pipe::allocate_back_from` / `allocate_from`); the path with room does the same work (MSVC listing: 41
  instructions executed against 42). A self-move-assignment (`p = std::move(p)`) freed the buffer and kept the pointer;
  it now leaves the pipe as it was.
- **A framing error closes the connection on the event that carried it (Huly QB-293).** A framer that rejects its
  input marks itself not-ok and answers 0 -- qb's own `size_as_header` on a zero-length header -- which ended the
  framing loop of `async::input<>` and `async::io<>` like "need more bytes": the read reported success and the
  connection outlived the protocol error until another event, which a silent peer never sends. The loop now checks the
  protocol once more on its way out and gives the verdict it gives after `onMessage()`: reason `-1` and disposal on this
  event, or -- `io<>` with a reply already queued -- the reply delivered first. The file watcher's reader reports the
  same failure instead of success. One predicted branch per read event.
- **A graceful close is never swallowed, nor cut short (Huly QB-294).** On Windows, the error label of the io bases
  returned without disposing when the thread's last socket error read `WSAEWOULDBLOCK` and no reason was set: a genuine
  would-block never reaches it (the read and write paths return first, on the same error), so the one path it caught
  was the graceful close of `close_after_deliver()`, reading a stale error some earlier call left -- the connection
  stayed open, its peer never saw the close. The exemption is gone from `input<>`, `output<>` and `io<>`. The same close
  was cut short on every platform: with an output larger than the socket takes at once and a peer still writing, a
  read readiness that arrived alone fell to that label and disposed at once, losing the undelivered output; the
  component now stops watching reads and finishes the delivery. Pinned by
  `DuplexCloseAfterDeliverDisposesWhateverTheLastSocketErrorSays` and
  `DuplexCloseAfterDeliverDeliversEverythingWhileThePeerKeepsWriting` (64 MiB delivered, the peer writing meanwhile).
- **`io_handler::extractSession()` survives an `extracted` hook that changes the registry (Huly QB-306).** It kept the
  registry iterator across the session's `on(event::extracted&&)`: a hook that registered sessions rehashed the table
  and the erase that followed used a freed bucket array; a hook that extracted the same session freed the node first
  (ASan: `heap-use-after-free` both ways). It now looks the session up again after the hook, and reports failure -- a
  default transport and `false` -- when the hook extracted or replaced it. `registerSession()` likewise returns
  `nullptr` when its server's `on(session&)` hook took the session away, instead of a pointer to a session that died
  as the call returned.
- **AEAD encryption of 4 GiB or more no longer encrypts only a fraction of it, and every other `int` length
  `qb::crypto` hands OpenSSL is checked (Huly QB-973, QB-344).** OpenSSL's update functions, `RAND_bytes`, the base64
  BIO calls and `PKCS5_PBKDF2_HMAC` take an `int` length and qb passed its `size_t` sizes unchecked, so they wrapped
  modulo 2^32: `encrypt()` of 4 GiB + 17 bytes returned the AES-GCM ciphertext of 17 bytes with a valid tag
  (measured: 33 bytes out, no error), `generate_random_bytes()` / `secure_random_fill()` past 4 GiB left the buffer
  zero beyond its first bytes, and the base64 codecs failed past INT_MAX. Every such call now goes through one
  helper, `qb::detail::for_each_openssl_chunk`: `encrypt()` / `decrypt()` feed their AAD and data a chunk of whole
  blocks at a time (one cipher stream, so the output is the same), `RAND_bytes` fills a chunk at a time, the base64
  encoders write with `EVP_EncodeBlock` straight into the result -- the memory BIO they used could not grow past
  ~1.6 GB at all -- and the decoders read a chunk of whole quanta at a time. A length that cannot be split (the
  PBKDF2 password, salt and key length -- `derive_key()` past INT_MAX used to derive the remainder into a full-size
  buffer --, an HMAC key) throws `std::length_error` instead of wrapping, `pbkdf2()` (noexcept) returning its empty
  failure result and `verify_password()` false. `decrypt()` no longer copies the ciphertext. Below INT_MAX nothing
  changes. Proven by opt-in multi-GiB cases (`CryptoBeyondIntMax.*`, run by name with
  `--gtest_also_run_disabled_tests`; ~13 GB of memory), red on the old code and green on MSVC and g++, and by an
  always-on test of the chunking.
- **No OpenSSL handle of `qb::crypto` leaks when an allocation or a nested call throws (Huly QB-345).**
  `encrypt()`, `decrypt()` and some fifteen asymmetric paths -- Ed25519 / X25519 / RSA / EC key generation, sign,
  verify and exchange, the JWT ECDSA signature conversions -- held raw contexts and keys while allocating a
  `std::vector` or calling a helper that throws (`key_to_pem`), and freed them by hand on the error paths they knew
  about. Every handle is now owned (`qb::detail::openssl_ptr`) from the line it is created. qb has no
  allocation-failure hook to witness the leak: the proof is the review and the suites clean under ASan/LSan.
- **`crypto::range_byte` holds the 256 byte values, and `generate_random_string` refuses an empty alphabet
  (Huly QB-342).** The alphabet was built with `std::string_view`'s `const char *` constructor and its first
  character is a NUL: it was empty, so `generate_secure_random_string(n, range_byte)` threw and
  `generate_random_string(n, range_byte)` indexed past it (an access violation on MSVC, a null-pointer offset
  under UBSan). The plain generator now throws `std::invalid_argument` on an empty alphabet, as the secure one does.
- **`generate_random_string` accepts a string literal or a character array (Huly QB-343).** The documented array
  overload took `const T range[N]` -- a pointer, `N` never deduced, not even `static` -- so no such call compiled.
  It is now `static`, takes the array by reference and draws from every element but a literal's terminating NUL.
- **`decrypt_with_metadata` opens an envelope sealed over an empty plaintext (Huly QB-346).** `decrypt()` returns
  an empty vector both for an AEAD authentication failure and for an empty plaintext, and the envelope read every
  empty result as a failure: what `encrypt_with_metadata` had just sealed never opened. It now tells the two apart;
  a wrong key or a tampered metadata still fails. `decrypt()`'s own contract is unchanged.
- **A JWT `nbf` or `exp` above INT64_MAX is `INVALID_FORMAT`, not a negative date (Huly QB-348).** nlohmann's
  `is_number_integer()` is also true for an unsigned value and was tested first, so `nbf: 18446744073709551615`
  was read as -1 and a far-future not-before passed as already active (`verify_not_before` is on by default).
  Unsigned is read first now, and a value past INT64_MAX fails closed.
- **`jwt::verify` and `jwt::decode` take exactly three non-empty segments (Huly QB-349).** The `std::getline` split
  dropped a final empty field, so a valid token with one more `.` still verified, and an empty header or payload
  got past the format check. Such tokens are now `INVALID_FORMAT` (`decode` throws `std::runtime_error`).
- **`qb::to_number_prefix` reads one sign, as `strtol` does (Huly QB-359).** It skipped a leading `+` and let
  `std::from_chars` accept the `-` after it: `"+-7"` parsed as -7, all three bytes consumed. It is now no conversion
  (`std::nullopt`). Reached through the JWT string NumericDate, qbm-http's parameter validator and the pgsql text
  decoders.

- **`qb::ring_buffer` no longer destroys the element it evicts before the replacement exists (Huly QB-278).** A
  full ring (`Overwrite = true`) destroyed its oldest element and then constructed the new one in that slot: a
  constructor that threw left a dead slot still counted live, destroyed a second time by `clear()` or the destructor,
  and `push_back(front())` -- or any value naming the oldest element -- was read after its destructor had run. The
  replacement is now built first, while the victim is alive, then moved into the slot; a throwing constructor leaves
  the ring untouched. When `T`'s move constructor may throw (or `T` is not movable) the oldest element is dropped
  first and a throw leaves `capacity() - 1` live elements. Proven by `tests/core/unit/container/ring-buffer.cpp`,
  the container's first test.
- **`mpsc_unbounded_queue::pop` leaves the queue intact when the move-assignment throws (Huly QB-281).** It advanced
  `head_` before moving the value out, so a throwing move-assignment orphaned the old dummy node (a leak) and left an
  item counted but unreachable: `size()` stuck at 1 on a queue whose `pop` returned `false`. The value is now moved
  first and the queue committed after; the item stays at the head, still counted, and the next `pop` returns it.
- **The fixed-producer `mpsc::ringbuffer::enqueue<Index, false>(items, n)` takes as many items as fit (Huly
  QB-280).** That one bulk overload dropped its `_All` argument and always enqueued all-or-nothing, returning 0 where
  a partial enqueue was asked for; it now forwards `_All` like its five siblings (a compile-time-index, a
  runtime-index and a round-robin bulk overload on each of the two variants). The engine's mailbox is the
  runtime-count variant and never reached it. The overload is spelled `enqueue_at<Index, false>(items, n)` since
  the rename under Changed (Huly QB-980).
- **`coroutine_scope::join_any()` on a scope with no task returns the `total_count()` sentinel (Huly QB-283).** It
  promised "the index of the first completed task, or `total_count()` if empty", but an empty scope -- never spawned
  into, or emptied by `prune_completed()` after every task finished -- was not a ready case: the caller parked where
  only a finishing task wakes it, and none ever would. An empty scope now answers at once with `total_count()`.
- **A `backpressure()` or `debounce()` stream abandoned before its source ends no longer leaves its producer running
  (Huly QB-289).** Both operators run their source in a coroutine of their own, and nothing told it the last consumer
  was gone: after an early terminal (`first`, `take`, `any`, `find`) or a stream dropped unread, it kept pulling the
  source into a buffer nobody read until the buffer or a permit ran out, then parked for the life of the thread --
  holding the source, taking every value later sent to a shared source channel, and keeping, on a caller-supplied
  semaphore, the permits of everything it had buffered, so the next stream on that semaphore waited forever. The
  stream and every copy of it now hold a lease on the producer: when the last one goes, the producer is destroyed
  wherever it waits and every permit it held is handed back. A copy still in use keeps it running. `debounce()` had
  no test at all; it has two.
- **A `make_pipeline()` whose handles are dropped without closing its input no longer leaves its worker parked for
  the life of the thread (Huly QB-981).** The worker co-owns both channels so that it never touches a freed one, and
  nothing else ended it: once the caller let go of both handles without closing `in`, nothing could feed the worker
  or read what it made, and it stayed parked on `in->recv()` -- or on `out->send()` when its output was full -- with
  its frame, the two channels and everything the transform captured. The two handles returned, and every copy of
  them, now share one lease on the worker, the one `backpressure()` and `debounce()` hold on their producer since
  QB-289 -- one mechanism for the three (`detail::worker_lease`): when the last handle goes, the worker is destroyed
  wherever it waits, `in` closed or not. It transforms nothing more then, and values still buffered in either
  channel go with the channels, so a coroutine that keeps feeding `in` or reading `out` after the caller's own
  handles are gone holds a copy of its handle, not a raw pointer. A copy still alive keeps the worker running.
  Pinned in `channel-lifetime.cpp` by `MakePipelineWorkerWaitingForInputEndsWithTheLastHandle` and
  `MakePipelineWorkerBlockedOnItsOutputEndsWithTheLastHandle` (the worker's frame never released on the base), with
  `MakePipelineWorkerServesWhileACopyOfItsHandlesLives` as the control.
- **A half-open `qb::CircuitBreaker` trial abandoned by frame destruction is released (Huly QB-297).** `ask_guarded`
  released its trial from the `cancelled_error` catch of an actor kill, but a frame destroyed while parked -- a
  `when_any` / race loser, a `with_deadline` expiry, a torn-down scope -- runs destructors, not catch blocks: the
  breaker stayed half-open and refused every later call through it, for good. And the release a kill did make was
  anybody's: a call admitted while the breaker was CLOSED, killed while another call's trial was in flight, re-opened
  the breaker under that trial, so a second trial could run beside it once the cooldown passed. The call admitted as
  the trial now holds it in a lease released by its verdict, its cancellation or its destructor -- naming its own
  trial (`on_abandoned(now_ns, trial)`, under Added) -- and a closed-state call releases nothing.
- **`qb::WorkerPool::remove()` resets the cursor when it empties the pool (Huly QB-298).** `remove(id)` drops every
  occurrence of `id`. When that emptied the pool with the round-robin cursor past 0, the cursor kept its value, and
  after a refill `next()` read past the end of the workers: the stale id the vector's capacity still held, never
  the worker just added. The cursor of an empty pool is now 0. Pinned by
  `WorkerPoolUnit.EmptyingTheRemoveOfADuplicatedIdResetsTheCursor`.
- **An uncapped `qb::Supervisor` with a restart window no longer keeps every restart time (Huly QB-299).** With
  `max_restarts = 0` and a non-zero `restart_window`, each restart recorded a timestamp, and only the cap check pruned
  them, which an uncapped supervisor never runs: a supervisor restarting a crashing child forever grew that history
  for its whole life. A restart time is now recorded only under a cap. Pinned, through `restarts_in_window()` (under
  Added), by `SupervisorRestartWindow.AnUncappedSupervisorKeepsNoRestartHistory`.
- **`qb::unordered_map` / `qb::unordered_flat_map`: `try_emplace` builds the mapped value from every argument (Huly
  QB-369).** The vendored fork passed `key, args...` to the pair's constructor, so `try_emplace(k)` and
  `try_emplace(k, a, b)` did not compile; only the one-argument form did. On a miss the mapped value is now built from
  all of `args`: in place in the node map (a type that is neither copyable nor movable fits), and as a pair moved into
  its slot in the flat map. A hit constructs nothing and does not move from its arguments.
- **`qb::unordered_map::merge` moves the elements it takes and leaves the others (Huly QB-372).** It copied every
  element of the source and left the source whole; the rvalue overload copied too, through const iterators, so a
  move-only mapped type did not compile. As with `std::unordered_map::merge`, an element whose key is absent now moves
  in and leaves the source, and one whose key is present stays in the source.
- **`bucket(key)` compiles on `qb::unordered_map` and `qb::unordered_set` (Huly QB-373).** It called
  `index_for_hash` as a member template, which it is not. On an empty table, whose `bucket_count()` is 1, it now
  answers 0: the hash policy still spans the two slots of the shared empty sentinel and could answer 1, past the
  table -- found by the new witness.
- **Moves of the ska tables across unequal allocators (Huly QB-370, QB-371).** The allocator-extended move
  constructor stole the source's storage whatever the allocators, and the destination later freed it through an
  allocator that had not allocated it. The move assignment, with unequal allocators that do not propagate,
  re-inserted the elements with the destination's OLD hasher and installed the source's afterwards: every key sat in
  the bucket of a hash the table no longer computed, and `find` missed it. Both now move the elements one by one into
  storage of the destination's allocator, the hasher and the equality installed first. Their `noexcept` was
  unconditional although that path allocates, so a `bad_alloc` there was `std::terminate`. It now holds only when the
  path cannot be taken: `is_always_equal`, or `propagate_on_container_move_assignment` for the assignment.
  `std::allocator` keeps the pointer steal. Only a stateful allocator reaches either defect; qb uses none. The tests are
  in `tests/core/unit/container/unordered-map-contract.cpp`.
- **`qb::string` compares, searches and prints its whole length (Huly QB-386).** A `qb::string` is its `size()`
  characters, and `assign(ptr, len)` keeps an interior `'\0'` -- but `compare` (so `<`, `<=`, ...), `==`, `find`,
  `contains`, `starts_with`, `ends_with` and `operator<<` read it with the C string functions, which stop at the first
  `'\0'`: `"a\0b"` was equal to `"a"` and to `"a\0c"`, a needle after an interior NUL was never found, and a stream got
  the prefix. They now work on `std::string_view(*this)`, with `std::string`'s semantics; an operand given as
  `char const *` is still read up to its NUL, as `std::string` reads one. A char BUFFER is read the same way: the
  constructor, `assign()` and `operator=` taking a char array -- what a non-const array reaches, a literal takes the
  `char const *` overload -- took `N - 1` characters of any array, so `char buf[32] = "abc"` gave a `size()` of 31,
  its tail of NULs included, and an unterminated `char raw[3]` lost its last character; they read up to the first NUL,
  never past the array. **Observable difference:** a string holding an interior or trailing `'\0'` -- for instance one
  grown by `resize()` -- no longer equals its NUL-free prefix, and `operator<<` writes those NULs; a string built from
  a char buffer holds the characters before its first NUL. Strings without a NUL, and string literals, compare, search
  and print exactly as before.
- **`qb::string::assign` from a view of the same string is well defined (Huly QB-387).** `s.assign(s.data() + 1, n)`
  copied with `memcpy` over the bytes it was reading: undefined, and reported by ASan as `memcpy-param-overlap`. It
  copies with `memmove`. `append` keeps `memcpy`, whose source cannot overlap the bytes past `size()` it writes.
- **`qb::io::cout` / `qb::io::cerr` never terminate the process (Huly QB-388).** The line is written in the
  destructor, and a destructor is implicitly `noexcept`: a write to a standard stream whose exceptions the program
  enabled (`std::cerr.exceptions(std::ios::badbit)` over a failing stream), a lock or an allocation failure ended in
  `std::terminate`, past any `try` around the statement. That included the coroutine crash reports, which write
  through `qb::io::cerr` at the moment something already went wrong. The write is best-effort: a line that cannot be
  written is lost, the process is not. `qb::string`'s `operator<<` and `operator>>` had the same flaw -- both
  `noexcept`, both terminating on a stream that throws -- and keep their signatures: the failure stays in the stream's
  state, which the failed operation has already set, and the target of a failed read is left unchanged.
- **`qb::format_utc` and `qb::date::from_wall_time` floor a pre-epoch instant (Huly QB-284).** Both took
  `unix_seconds()`, which truncates toward zero, so every pre-epoch instant with a fraction of a second was labelled
  with the NEXT second -- `-500 ms` printed `1970-01-01T00:00:00Z` and fell on 1970-01-01 instead of
  `1969-12-31T23:59:59Z` and 1969-12-31. A calendar label is the second (or the day) that contains the instant; both
  floor now. `unix_seconds()` keeps its truncation, which its contract states.
- **`qb::parse_utc_offset` and `qb::format_utc_offset` no longer overflow `int32` (Huly QB-285).** The parser added
  hours, minutes and seconds in `int`: `"+999999"` was signed overflow and came back as a wrapped offset. It composes
  in 64 bits and answers `std::nullopt` when the total does not fit an `int32_t` (each field is still not
  range-checked: `"+99:99"` parses, as documented). The formatter negated `INT32_MIN` in 32 bits and printed
  `"--596523:-14"`; it prints `"-596523:14"`.
- **The one-shot zlib `compress()` / `uncompress()` take any `std::size_t` length (Huly QB-353).** zlib counts bytes
  in a 32-bit `uInt`, and the one-shots narrowed their lengths unchecked -- the checks sat under `#ifdef DEBUG`, which
  qb never defines: 4 GiB + 17 bytes of input were compressed as 17, into a valid stream of those 17, and an uncompress
  whose output window (twice its input) passed 4 GiB counted bytes zlib had never written. The input now goes to zlib
  in slices it can count, `Z_NO_FLUSH` until the last one, and no output window is wider than zlib can count
  (`qb::compression::detail::deflate_into` / `inflate_into`, the body of the generic templates and of the `pipe<char>`
  specializations alike); below 4 GiB the calls zlib sees are the ones it saw. Pinned always-on at the helpers' level
  with a 7-byte chunk (`CompressionOneShot.ZlibIsFedInSlicesAndWindowsItCanCount`), and end to end past 4 GiB by the
  opt-in `CompressionBeyondUIntMax` cases (`DISABLED_`, run by name on a host with about 10 GB to spare).
- **A one-shot compress or uncompress whose output throws releases zlib's state (Huly QB-354).** An exception from the
  output's growth -- a `std::bad_alloc` from `resize()` -- left the call between `deflateInit2` / `inflateInit2` and
  `deflateEnd` / `inflateEnd`, and zlib's state leaked. A guard armed right after the init releases it on every way
  out. The `pipe<char>` one-shots, which append to the pipe, also take back what they had appended when they throw: a
  truncated stream or a refused bomb left its partial output behind. Pinned by
  `CompressionOneShot.AThrowingOutputReleasesZlibStateAndAPipeIsLeftAsFound` (the leak shows under LeakSanitizer).
- **A gzip, deflate or zstd compressor called without input drains a flush that did not fit its window (Huly
  QB-355).** A call without `is_last` flushes what its input produced; when its output window was too small for that
  flush, the rest stayed inside zlib or zstd, and the call without input that should drain it returned at once with
  nothing -- the flushed data reached the peer only when more input came or the stream finished. The compressors now
  remember a flush that filled its window and run the codec on the empty call until it leaves room unused, as brotli
  already did. The provider contract (`codec_contract.h`) holds the case for the four codecs.
- **`qb::protocol::json_packed` frames a MessagePack value by its own lengths: a zero byte inside it is data (Huly
  QB-305).** The protocol ended each message at the first NUL, and MessagePack writes zero bytes inside values --
  `{"qty":0}`, the integer 0 being the byte 0x00, any 16-bit integer or length, a float, a string or a binary byte:
  such a message was cut, failed to decode, and closed the session. The protocol now reads the value's headers, each
  stating the length of what follows, steps over each payload, and requires the NUL right after the value; any other
  byte there is a protocol error. The wire is unchanged -- a sender still writes `to_msgpack(value)` then `'\0'` --
  and the framing bounds the nesting in the same pass (512, counted as before), so the SAX pre-scan the decode ran
  first is gone. Pinned by the `JsonPackedSessionParse` cases of `tests/io/unit/protocol/json-session-parse.cpp`.
- **`pipe<char>::put<qb::json>` writes a binary value (Huly QB-326).** Its switch had no case for `value_t::binary`
  and wrote nothing: `{"a":}` for a member, `[]` for an array holding one. A binary value is written the way `dump()`
  writes it, `{"bytes":[...],"subtype":...}`. Pinned by `JsonPipe.SerializesBinaryValuesAsDumpDoes`.
- **`std::hash<qb::jsonb>` agrees with `==` and never throws (Huly QB-384, QB-385).** It hashed `dump()`: values
  nlohmann compares equal but writes differently -- `1`, `1u` and `1.0` -- hashed apart, so a set kept both and a map
  missed its key; and `dump()` throws on a string that is not valid UTF-8, inside the `noexcept` hash:
  `std::terminate`. The hash is now structural (`qb::detail::json_hash`): the three number kinds hash as the double
  they compare as, `-0.0` like `0.0`, objects member by member in key order, binaries with their subtype, strings by
  their bytes. One equality of nlohmann's it does not follow: an unsigned above `INT64_MAX` compared with a signed
  integer through a wrapping cast (`json(UINT64_MAX) == json(-1)`), which would make every small negative integer
  collide. Pinned by `Jsonb.EqualValuesHashAlike` and `Jsonb.HashingAStringThatIsNotUtf8DoesNotThrow`.
- **`qb::byteswap(bool)` compiles in C++20 (Huly QB-358).** The contract admits every integral type, `bool`
  included, and the C++23 path (`std::byteswap`) took it, but the portable fallback ran `std::make_unsigned_t<bool>`,
  which is ill-formed: a C++20 build could not swap a `bool`, nor a `bool`-based `qb::endian::byteswap` call. A
  one-byte type is now returned unchanged on both paths, as `std::byteswap` does. Pinned at compile time by
  `qb-core-test-unit-endian`.
- **`FindGperftools` reports what it found (Huly QB-390).** It set no `Gperftools_<C>_FOUND`, so
  `find_package(Gperftools COMPONENTS PROFILER)` failed with `libprofiler` present, and it required only the header,
  so the headers alone made the package "found" and qb reported profiling ON while linking nothing. Each component
  now says whether its library was found, the package needs the headers plus `libprofiler` or `tcmalloc`, and
  `QB_WITH_PROFILING` asks for the `PROFILER` component: a host with the headers alone, or `tcmalloc` alone, now gets
  the warning and profiling off. Pinned by `qb-io-test-unit-find-gperftools`, a configure-time project over fake
  prefixes, hermetic against a gperftools installed on the host.
- **Under a multi-config generator a test sits beside its DLLs (Huly QB-391).** qbConfig.cmake's
  `CMAKE_RUNTIME_OUTPUT_DIRECTORY_<CONFIG>` initialised the per-configuration output property of every target, which
  wins over `RUNTIME_OUTPUT_DIRECTORY`: under Visual Studio and Ninja Multi-Config every test and benchmark landed in
  `bin/`, while the runtime-DLL deployer filled `bin/tests/<CONFIG>` -- the executables loaded only because ctest's
  working directory happened to hold the DLLs. `qb_add_test` and `qb_add_benchmark` now pin each configuration to
  `bin/tests/<CONFIG>` and `bin/benchmarks/<CONFIG>`, and the per-target fallback deployer (no vcpkg tree) copies to
  the executable's own directory. Pinned by `qb-io-test-unit-multiconfig-layout`, registered for multi-config
  generators only.
- **A macOS universal build gives each slice its own architecture (Huly QB-392).** The first slice of
  `CMAKE_OSX_ARCHITECTURES` decided for every slice: `x86_64;arm64` compiled the arm64 slice with `-march=x86-64`,
  and `arm64;x86_64` compiled the x86_64 slice with `QB_ARCH_ARM64=1`. A universal build now publishes `QB_ARCH_64`
  for every slice, gives `QB_ARCH_ARM` / `QB_ARCH_ARM64` to the arm64 slices only and the `-march=x86-64` baseline
  to the x86_64 slice only (through `-Xarch_<slice>`), ignores `QB_ENABLE_NATIVE_ARCH` with a warning, and refuses a
  slice other than `x86_64` and `arm64`/`arm64e`. Pinned by `cpu-topology`, whose preprocessor check fails the
  build of a slice whose published ARM macros disagree with its target.
- **The stduuid fork installs and is found on its own (Huly QB-375, QB-376).** Built standalone, its default
  configuration installed a `gsl/` directory deleted in the C++20 migration, so `cmake --install` failed; and the
  version file was named `stduuid-version.cmake` beside `stduuid-config.cmake`, so a versioned
  `find_package(stduuid 1.0)` rejected the package. `std::span` is now unconditional (the `UUID_USING_CXX20_SPAN`
  option is gone with the branch it selected) and the version file is `stduuid-config-version.cmake`. qb's embedded
  build never took either path.
- **The scaffolders leave alone a directory they did not create (Huly QB-396).** `qb-new-project.sh` and
  `qb-new-module.sh` refused an existing target, then fetched the template, then ran `mkdir -p`: a directory created
  in between -- a second scaffold of the same name, the user -- was merged into, and removed by the cleanup of a later
  failure. The target is now created with `mkdir` alone, the check that decides, and one that appeared meanwhile is
  refused and left as it was. Pinned by scaffold.yml's new control, a git shim that plants the directory during the
  fetch.
- **A failed template probe stops the scaffolders instead of choosing another template (Huly QB-397).** The ref
  probe distinguishes present, absent and could-not-tell, but the template loop read anything but "present" as
  "absent": one network blip on the `v<version>` probe handed out the development line or the default branch, as
  if it matched. Could-not-tell now stops the run, naming `QB_TEMPLATE_REF`. Pinned by scaffold.yml's failing-clone
  control, which now runs the probe path and the fetch path.
- **A UDP datagram is framed on its own (Huly QB-303).** `transport::udp` appended each datagram to the input buffer
  and the protocol framed across datagrams, so an incomplete tail from one peer was completed by the next datagram --
  another peer's -- and the reply went to that second peer. The design the transport already declared
  (`has_reset_on_pending_read`) is honoured now: after each datagram `io<>` / `input<>` emit `event::pending_read`
  (unchanged, free when unhandled) and then drop what is left, the input buffer and the protocol's partial state. A
  datagram carries whole frames; a stream transport compiles the branch out. **Behaviour change:** a frame split across
  datagrams is no longer reassembled -- that reassembly is what spliced one peer's bytes onto another's. Caught by a
  two-peer text-protocol test that read `abcdef` on the base.
- **A refused first append to a UDP `out()` leaves nothing behind (Huly QB-304).** The proxy rolled the payload back
  but kept the datagram header it had opened for it, so the next `write()` sent an empty datagram. A refused append
  now leaves the queue exactly as it was, with `EMSGSIZE`.
- **Windows: `tcp::socket::bind` and `connect` accept a socket opened but not yet bound (Huly QB-310).** The
  family check compared the socket's local endpoint with the target, and an unbound Windows socket has none
  (`getsockname` fails), so `init(AF_INET)` then `bind` or `connect` was refused there and nowhere else. An unknown
  local family no longer refuses, in the four paths; a known mismatched one still does.
- **Windows: `test_nonblocking()` follows the timed socket helpers (Huly QB-318).** `connect_n`, `send_n` and
  `recv_n` switch `FIONBIO` on the descriptor, and Windows cannot read that mode back, so `test_nonblocking()` reads
  a cache those members never updated: after a timed connect it still said non-blocking. The members record the mode
  each leaves -- blocking for the timed forms, non-blocking for the untimed connect -- and the untimed `pconnect_n`
  goes through the member.
- **`udp::socket::set_multicast_ttl(0)` sets 0 (Huly QB-311).** The clamp's floor was 1, so a TTL of 0 -- keep the
  datagrams on this host -- was silently widened to the local network. Clamped to [0, 255], the IPv6 hop limit
  likewise.
- **`socket::xpconnect` reaches an IPv4 loopback target on a host with no routable IPv4 (Huly QB-319).**
  `getipsv()` counts only globally-routable addresses, so a host whose only IPv4 is 127.0.0.1 -- a network
  namespace, a sandbox -- reported none and `xpconnect("127.0.0.1", ...)` was refused. A 127/8 or 169.254/16 target
  is attempted whatever the host advertises, the IPv4 twin of the rule IPv6 local-scope targets already had.
- **`sys::file` sets the errno it promises (Huly QB-320).** `read()` and `write()` on a closed file returned -1 with
  errno untouched, and on Windows a refused `open()` never translated `GetLastError()`. They set `EBADF`, and the
  Windows open maps the Win32 error (`ENOENT`, `EACCES`, `EEXIST`, ...) as the CRT does.
- **An endpoint assigned from itself keeps its address (Huly QB-322).** `e = e`, `e.as_is(&e.sa_)`,
  `e.as_is_raw(&e, ...)` and a UDS `e.as_un(e.un_.sun_path)` cleared the object before reading the source, which was
  the object: the endpoint came out `AF_UNSPEC` (and the copy overlapped itself). Self-move-assignment reaches the
  same code, endpoint having no move assignment.
- **`endpoint::ip(text)` leaves a valid sockaddr (Huly QB-323).** It set the family and the address only: on a
  default endpoint `len()` stayed 0 -- the length `bind`, `connect` and `sendto` hand the kernel -- and a v4 turned
  v6 kept the old length and the old IPv4 address in `sin6_flowinfo`. A family change now sets the length and clears
  the other family's fields, keeping the port; a text that does not parse leaves the endpoint unchanged.
- **A throwing resolver or interface callback no longer leaks the native list (Huly QB-324).** `socket::resolve_i`
  and `traverse_local_address` freed the `getaddrinfo` / `getifaddrs` list after the loop, so a callback that threw
  -- `resolve_endpoints()` allocates in it -- leaked it. The list is owned across the callback; the exception still
  propagates and the socket error the callback leaves still survives the free.
- **A pending TLS client handshake no longer spins the event loop (Huly QB-301).** The async connectors re-armed a
  pending handshake for read AND write, losing the direction OpenSSL had asked for. After its ClientHello a client
  waits for the server's flight, and a connected socket is always writable, so a level-triggered backend (epoll,
  kqueue) woke the loop on every pass and re-ran `SSL_do_handshake` -- re-attaching the descriptor each time -- until
  the server answered: a busy core for a round trip, on every TLS connect, STARTTLS upgrade included. The three paths
  (a direct connect, the turn that completes an in-progress one, a STARTTLS upgrade) now arm the direction
  `handshake_wants_write()` reports; a socket type without it keeps both. Pinned by
  `PendingHandshakeThatWaitsToReadIsNotWokenByWriteReadiness` and
  `PendingHandshakeThatWaitsToWriteIsWokenByWriteReadiness` (`tcp-connector-state-machine.cpp`, both paths) and, on
  a real `ssl::socket`, by
  `PendingHandshakeWaitsForTheServerWithoutSpinning` (`tls-starttls-upgrade.cpp`), red on every backend (wepoll
  included: 1649 handshake steps before the server answered, against 1). The connector's fake socket now hands the
  loop a `socket_type`, as a real socket does: its `int` was read on Windows as a qev fd-table entry and killed after
  one error pass, which is why `IoEventCompletesPendingHandshake` was skipped there as if wepoll reported write
  readiness once -- it runs on Windows again.
- **An ALPN list set through `ssl::listener::set_supported_alpn_protocols` is the context's (Huly QB-308).** The
  listener owned the list and registered its address as the context's selection-callback argument, but the context
  outlives the listener whenever it is shared or a connection still holds it: a context that outlived the listener
  selected from freed memory (a heap use-after-free on the next handshake), and after `reload_context()` the next call
  rewrote the list the previous context's connections negotiated from. The list now lives on the context, where
  `Context::alpn()` keeps it. Pinned by `TheAlpnListStaysWithTheContextAReloadLeaves` and
  `TheAlpnListOutlivesTheListenerThatSetIt` (`tls-context-reload.cpp`; the second is red under ASan).
- **`ssl::socket::request_ocsp_stapling(false)` withdraws the request it documented (Huly QB-309).** On a socket whose
  `SSL` already existed, `false` changed nothing, so a request set before stayed. It now clears this connection's
  request -- and never the context's: a client whose context judges staples (`Context::on_ocsp_response`, which asks
  on every connection) keeps asking, because OpenSSL runs the status callback only for a connection that asked, and
  withdrawing it there would skip the verdict instead of failing it. Pinned by
  `OcspRequestIsWithdrawnOnALiveHandleButNeverTheContexts` (`ssl-context-config.cpp`).
- **A server presents the whole certificate chain its file holds (Huly QB-611).** `Context::server` /
  `Context::identity`, `create_server_context` and `configure_client_certificate` read only the first certificate of
  the PEM file, so a certificate an intermediate issued was presented alone, and every verifying peer that did not
  already hold the intermediate failed the handshake ("unable to get local issuer certificate"). All three load the
  chain (`SSL_CTX_use_certificate_chain_file`), as the QUIC transport already did; a file with only the leaf is
  served as before and the verification is unchanged. `Context::error()` names `SSL_CTX_use_certificate_chain_file`.
  Pinned by `AServerPresentsTheWholeChainItsCertificateFileHolds` (both server loaders, and a leaf served without
  its intermediate still refused) and `AClientPresentsTheWholeChainItsCertificateFileHolds` (mutual TLS)
  (`tls-peer-verification.cpp`).
- **`listener-io-cadence` no longer fails when the host stalls a case past its poll interval (Huly QB-975).** A
  test fix; the library is unchanged. Four cases assert what a non-blocking pass does inside a 50 ms io poll
  interval, and assumed their passes ran inside it: on a loaded macOS runner a 3 ms sleep overran the interval, the
  pass legitimately polled and delivered, and `TimersAndPendingEventsIgnoreTheCadence` read one delivery where it
  expected none. Each case is now an attempt that judges its own window on the cadence's counter --
  `qb::tsc_ticks()` against `io_poll_interval_ticks()`, the reading and the threshold the listener judges on --
  asserts the inside-the-interval outcome only when the window held, and is replayed otherwise, twenty times at
  most: a stall spoils one attempt, while a pass that never fits inside the interval spoils every one and still
  fails the case. Each attempt runs on a fresh thread, so on a fresh listener: the cadence state outlives
  `listener::clear()`, and in declaration order the timers case had opened its interval inside the case before it.
  The blocking-pass case's 40 ms bound is replaced by the same judgement. The rest of the class, the same way:
  `listener-timer-gate`'s `ASocketKeepsItsCadence` (identical; both files now share
  `tests/io/shared/io_cadence_window.h`); its 2 ms bound on how late a 5 ms timer fires, now "no pass that began past
  the deadline leaves the timer unfired, and no pass that ended before it ran the loop", read on the loop's own clock
  (a pass that reads the deadline exactly may run the loop and leave the firing to the next one, the loop firing only
  a deadline strictly past -- on Windows' 100 ns clock that pass is the rule); its
  12 ms bound on the raw-arm negative control, now "the first pass after the arm fires it", counted only when that
  pass came within the timer's 20 ms and replayed otherwise -- so the binary needs no `serial` slot any more;
  `timer-timeout`'s `UpdateTimeoutDefersTheDeadline`, which reads each refresh-to-pass gap on the loop's clock and
  replays an attempt in which one reached the timeout; and `core-park-wake`, whose two wake bounds are half the
  500 ms park cap instead of a tenth -- a wake that fell through to the cap is ~480 ms late, while 50 ms is a stall
  the macOS runner reached.
- **The CPU counter's calibration keeps a delay between two reads out of the rate (Huly QB-1013).** The listener --
  for its io cadence and its timer gate -- and the coroutine suspension tracker measured `qb::tsc_ticks()` against
  `mono_now()` over 200 µs as two pairs, the clock then the counter at each end of the window, and whatever ran
  between a pair's two reads -- an interrupt, a preemption, a VM exit -- went into the rate, multiplied by the window
  over the delay. Measured with a 1 ms sleep injected between the closing pair's reads, against a 50 ms bracketed
  reference: the counter read 6.3-6.5 times too fast on WSL2 g++-14 (9.0-10.5 on MSVC, whose 1 ms sleep lasts
  longer), every io interval as many times longer, and on a core that never parks a 100 ms timer fired after
  616-634 ms (885-1030 on MSVC), the timer gate's estimate of the elapsed time as many times short; between the
  opening pair's reads the rate came out near zero instead (an interval of nothing, a clock read on every pass), and
  with nothing injected one MSVC run in three still read 0.8 % off. Both now call
  `qb::detail::calibrate_tsc_per_ns()` (`qb/system/time.h`), which reads each end's clock between two counter reads
  and keeps the tightest of five such brackets, so a delay lands in a bracket that is not kept: with the same
  injections the rate stays within 0.03 % of the reference and the timer fires at 100 ms on both compilers, for
  0.2 µs (g++) and 0.3 µs (MSVC) more than the 200 µs spin (medians of 200 calibrations each). Pinned by
  `TscRate.ADelayBetweenAnyTwoReadsLeavesTheRateWhereItWas` (`tests/core/unit/system/time.cpp`: a 1 ms delay swept
  over every read of the measurement on a virtual clock and counter). `listener::_io_poll_due()`, which nothing
  called, is removed.
- **The listener's timer gate runs the loop only on a pass that will fire the timer (Huly QB-1016).** The gate of a
  non-blocking pass judged the earliest deadline due when it was AT or before its clock reading (`next <= now`) and
  ran the loop with that reading (`ev_now_set`); qev's `timers_reify` fires only a deadline STRICTLY before the
  loop's time. A pass that read the deadline exactly therefore ran `ev_run` for nothing and left the firing to the
  next pass -- on a clock that moves in 100 ns steps, Windows', the first pass past a deadline reads it exactly, and
  every pass in that 100 ns did the same. The gate now judges with the loop's own rule (`qb::detail::ev_deadline_passed`,
  `qb/system/time.h`) on the very reading it hands over, so it runs the loop exactly when the loop fires; the timer
  fires on the same pass as before. The comparison is one instruction either way: `setae` became `seta` in
  `listener::_nowait_gate`, and every other function of qb-io and qb-core compiles identically (g++-14 -O3 objects,
  MSVC /FAs listings). Measured with `dev/bench/ab.py` (`qb-io-bench-timer-dispatch` and `qb-io-bench-async-hotpaths`,
  every case; 3 physical copies a side, 6 rounds, seed 7101, a reserved host): all 14 cases level on MSVC, deltas
  -1.2 to +0.8 % each inside its A/A spread; 12 of 14 level on WSL2 g++-14, and the two register/unregister cases read
  +0.24 % and +0.67 % past a tight A/A run code that is byte-identical at the same addresses on both sides (the two
  binaries differ by that one `.text` byte), read -0.01 % and +0.38 % (level) with seed 7202, and moved by up to
  0.52 % when the control was measured against itself. Pinned by
  `ListenerTimerGate.ADeadlineExactlyAtThePassTimeIsDueNeitherForTheGateNorForTheLoop` (on a supplied clock, every
  platform) and by one loop run per fired timer in `ATimerWithinReachFiresOnTheFirstPassAfterItsDeadline` (red on
  MSVC before the change).
- **`qb-io-bench-timer-dispatch`: the two "dispatch" cells measured inline calls (Huly QB-300).**
  `async::callback(fn, d)` with `d <= 0` calls `fn` before it returns and never reaches the loop, and both cells armed
  that way. `BM_Callback_ImmediateDispatch` read its baseline AFTER the inline fire, so its predicate could never
  hold and every iteration burned the drain's whole budget -- 1 000 000 empty `EVRUN_NOWAIT` passes, 3.13 ms an
  iteration on MSVC in the 3.3 wave-1 A/B -- while its final count still matched, each inline call counting one fire;
  `BM_Callback_BulkDispatch` fired its batch while arming it and measured `count` direct calls. The file now keeps
  four kinds of case apart, each asserting its path outside the measurement: `BM_Callback_ZeroDelayInline` (the
  inline control: no pass is ever run, no watcher may be registered), `BM_Callback_TimerDispatch` and
  `BM_Callback_BulkTimerDispatch/timers:N` (a 1 ns delay, the timer path: the baseline taken before arming, nothing
  may fire before the first pass, the passes between arm and fire counted -- `passes_per_fire`,
  `passes_per_batch` -- and a fire that needed none refused), the zero-delay `scoped_callback` and the rearm-only
  case unchanged. A figure quoted for the two retired names, the QB-1016 A/B above among them, measured empty passes
  and inline calls, not a dispatch. Benchmark and docs only; `callback`'s semantics are unchanged.

### Documentation

- **Actor lifetime and handle dereference guidance corrected (Huly QB-1050).** A remaining
  error-handling example treated `is_alive()` inside a delayed `[this]` callback as a safety guard;
  that check reads the destroyed actor itself. The guides now use an actor-scoped wait or an owned
  `scoped_callback`. `ActorHandle::get()` is nullable, while `operator->` and `operator*` require
  `ready()` and assert in debug; rules, the `llm/` reference and book pages now agree.
- **`addRefHandle<T>()` is `addRefActor<T>()` marked `[[nodiscard]]`, not a compatibility alias (Huly QB-982).**
  Its doc, the `llm/` pair and five book pages called it an alias "retained for source compatibility" -- against the
  rule that no deprecated alias exists since 3.0, and against `addRefActor`'s own doc, which sends a caller who wants
  the handle to `addRefHandle`. They now say what it is: the same call, flagged by the compiler when the handle is
  dropped; `addRefActor` stays the spelling for a fire-and-forget child.
- **`3_qb_io/coroutines.md`: `async_stream::reduce` takes the seed first.** The book's prose still said
  `reduce(f, initial)`, the 3.0 order reversed, under an example that already called `reduce(0, f)`.
- **`6_guides/error_handling.md`'s supervision section rewritten with death watch (Huly QB-51).** It said qb-core
  ships no supervisor (`qb::Supervisor` has shipped since 3.0), and its liveness example armed
  `qb::io::async::callback([this] ...)` with an `is_alive()` guard -- the shape the API rules forbid, the guard being the
  use-after-free once the timer outlives the actor. It now teaches death watch for an actor that is gone, a
  `qb::ping` loop in a `spawn()`ed coroutine -- cancelled with its actor -- for one that is stuck, and the watch mode of
  `qb::Supervisor`; the failure table, the summary and the FAQ say the same.
- **Book citations re-derived where the strengthened guards found them wrong (Huly QB-254).** Five ranges started
  on the blank line above the block they meant (`0_foundations/buffers.md`, `6_guides/getting_started.md`,
  `migration_guide.md`, `production_checklist.md` twice), and the seven slash-joined `src:` comments of
  `3_qb_io/coroutines.md` carried 18 wrong elements -- the second of every `/:` pair was read by no guard --
  among them `scoped_write_lock`, `with_semaphore`, `with_lock` and six `async_stream` methods cited on their doc
  comments. `scripts/cite-check.py` (shared by the four repos) now reads what it skipped: a blank target in the
  `src:` form, a range whose first line is blank, a bare basename with a line spec, slash-joined line lists, a
  citation inside a token that does not parse whole, and another project's file against the sibling checkout in the
  superproject; `scripts/llm-guard.py` no longer drops the second element of a `/:` pair.
- **The qb-io book: a call that blocks, and what an actor's kill does to a parked coroutine (Huly QB-69).**
  `3_qb_io/coroutines.md` gains "Offloading blocking work"; `gaps.md`'s remedies for a blocking file read, a DNS
  lookup, a KDF and a compression -- "a thread you own" -- are `offload` now, with a resolve-on-the-pool recipe;
  `async_system.md` names the pool as the one set of threads qb-io starts. And one sentence of `coroutines.md` was
  wrong: it listed `Actor::kill()` among what destroys a parked frame. A kill cancels the actor's scope, which wakes
  the cancellation-aware operations of its context -- `ctx.cancellable` and `ctx.offload` destroy the frame they
  wrapped -- and destroys nothing else: a spawned coroutine parked on anything else is neither woken nor reclaimed.
- **The SPSC ring's `empty()` is documented consumer-only everywhere (Huly QB-282).** A stale comment above it
  ("reads the published indices ... so either thread may ask") predated the 3.2 private-line layout -- `empty()` reads
  the consumer's private read index -- and the readme's API block filed it under "either side"; the MPSC
  `has_data()` comments said the same. All now say consumer thread only, which is how the engine calls them.
- **`0_foundations/containers.md`: `qb::ring_buffer` has a `size()`** -- the page said it had none and that the live
  count came from the iterators; the accessor has existed since 3.0 and the example uses it.
- **`endpoint(uint32_t)` and `addr_v4()` take and return host byte order.** Their comments said network byte order;
  the code applies `htonl` / `ntohl`, and the tests pin host order (`INADDR_LOOPBACK`).

## [3.2.1] - 2026-09-24

### Fixed

- **The scaffolders printed `warning: refs/tags/vX.Y.Z <sha> is not a commit!` before anything
  else (Huly QB-235).** `qb-new-project.sh` and `qb-new-module.sh` fetched the template with
  `git clone --depth 1 --branch <tag>`, and on an ANNOTATED tag -- what the template repositories
  carry -- Git 2.53 warns before performing the checkout anyway. The scaffold was correct; the
  first line a new user read said otherwise. The template is fetched by ref into a fresh
  repository and checked out detached (`git init` + `git fetch --depth 1 <url> <ref>` +
  `git checkout --detach FETCH_HEAD`), which is silent and lands on the same commit for a tag as
  for a branch; the default-branch fallback is unchanged.
- **A use-after-free of an actor object is visible again under AddressSanitizer (Huly QB-217).**
  Since the actor object moved into `qb::allocator::thread_arena` (3.2.0), a freed block went to
  its free list with nothing poisoned: a read through a dangling actor pointer -- a `this` captured
  by a loop-owned timed callback, an `ActorHandle` read without its gate, a `getService<T>()`
  pointer kept too long -- read the recycled block in silence (or the next actor of the same class)
  where `malloc` had given a `heap-use-after-free` with three stacks. In an AddressSanitizer build
  the arena now poisons every block it holds (a freed block with its link word, a chunk's
  unreserved tail) and unpoisons a block as it hands it out, so that read reports
  `use-after-poison` with the access stack; the chunks are unpoisoned before they go back to the
  slab cache. No other build carries a byte of it (`thread_arena::poisons_free_blocks` says which).
  Test: `ActorArenaPoison.AReadThroughAReapedActorIsReportedAsUseAfterPoison`, a death test
  registered in ASan builds only, which reports "failed to die" with the poisoning removed.
- **`qb::growable_ring` -- three edges of the container behind the coroutine queues (Huly QB-218).**
  Growth moved each element and destroyed its source as it went, so a move constructor that threw
  left the ring counting elements that no longer existed (a double destruction when it went); a
  `T` whose move may throw is now copied on growth (`std::move_if_noexcept`, the `std::vector`
  rule) into storage built before the old elements are destroyed, and a throw midway leaves the
  ring as it was -- every type the tree queues is nothrow-movable and takes the single pass it
  always did. An `emplace_back` whose argument named an element of the ring (`r.push_back(r.front())`)
  dangled across the growth it triggered; the value is built first now. `operator[]` formed
  `_head + i` past the storage before folding it back, out of bounds in the standard's terms and
  invisible to every sanitizer; it decides the wrap on distances. The storage never shrinks, which
  is now written where the type is; the +6.5 % the stream's chunk reads on macOS/libc++ (whose deque
  never paid the per-element allocation MSVC's did) is recorded in the header with the trade it
  buys. Tests: `AnArgumentNamingAnElementSurvivesTheGrowthItTriggers`,
  `AThrowingCopyOnGrowthLeavesTheRingIntact`, `IndexingWrapsAcrossTheStorageEnd`.

## [3.2.0] - 2026-09-21

### Changed
- **The embedded event loop's `ev.h` defaults are libev's again** (qev 5.1.0): a translation unit
  that includes `<qb/ev/ev.h>` without the generated `ev_config.h` the `qb::ev` target carries
  now gets libev's full watcher set rather than qb's reduced profile. qb's own builds and every
  consumer of the `qb::ev` target are unchanged: the configuration header is included first and
  decides. The Linux aio backend is compiled in only on request (`QB_EV_USE_LINUXAIO`).
- **The coroutine layer no longer queues in `std::deque`s: `qb::growable_ring` buffers the stream's
  chunks, the channel's values and every parked waiter (Huly QB-215).** MSVC's STL packs
  `sizeof(T) <= 8 ? 2 : 1` elements per deque block (16, 8 and 4 for 1-, 2- and 4-byte types), so a
  `std::deque<E>` of 64-byte events cost a heap allocation and a free per chunk and a
  `std::deque<std::coroutine_handle<>>` one every two parks, where libstdc++ packs 512 bytes per
  block. Found by the ask-cost probe: its `stream` mode ran at 69 ns per chunk on Windows against
  31 for a bare push while Linux sat at 24 vs 24 -- a factor two on one platform over identical code
  is a data structure, not codegen -- and confirmed by qb's own benchmarks, where the sync
  primitives with 64-512 parked waiters and the channel's try-send/try-recv ran 1.3-2x behind g++
  while the deque-free cells sat at the ordinary MSVC ratio. `qb::growable_ring<T>`
  (`<qb/system/container/growable_ring.h>`) is a power-of-two ring over storage aligned for `T`,
  doubled when full with the elements moved, one allocation per doubling and none per element,
  deque-shaped (`emplace_back`, `pop_front`, `front`, `operator[]`, iterators, `erase(it)`,
  `erase_at`) and destroying what it still holds; `ask_stream`'s chunk buffer, `channel<T>`'s
  value buffer and its sender / receiver / selector lists, and the waiter lists of `semaphore`,
  `async_mutex`, `async_rw_lock` and `async_event` use it (`barrier` and `async_latch` already
  kept a `std::vector`). Measured control `6712ef30` vs candidate, one quiet session per host,
  same-length executable paths: on Windows/MSVC 19.51 the probe's `stream` round trip 72.3 -> 36.3
  ns per chunk (a bare push 32), `async_mutex` -17 to -25 % and `async_rw_lock` write -16 to -22 %
  from 8 parked coroutines up, `channel::try_send` / `try_recv` -16 to -25 %, `channel` send/recv
  -30 % at 64 messages, the semaphore -5 to +2 %; the ask path and the push path unchanged on the
  real harness (bank-transaction 162.7 -> 163.4 and 110.8 -> 109.0 ns per unit, ping-pong
  30.2 -> 29.9, distributions overlapping). On WSL2 g++-14, where the deque was already amortised,
  the probe's `stream` mode is flat (24.7 -> 24.7 ns), `channel::try_send` / `try_recv` -27 to -30 %
  from 1024 messages up (past 64 elements a deque walks its block map on every push and pop, a ring
  bumps a pointer) and every sync primitive sits within the +-3 % band an untouched `std::vector`
  cell draws on the same binary.
  `growable-ring` pins the ring: order across wrap-around and growth, one live element per held
  item, 64-byte slots, the ordered erase.
- **`qb::ask` no longer allocates a coroutine frame: it returns an awaitable that lives in the
  awaiting frame (Huly QB-214, the "ask frame" loss point of QB-212).** `co_await qb::ask(...)`
  used to enter a `task<E>` whose whole body was "build the awaiter, stamp, push, `co_await` it": a
  pooled frame allocated and freed per ask, the initial suspend and the transfer into it, a
  `co_return` moving the 64-byte reply into the promise's `variant`, the final suspend and the
  transfer back, a second move out of the `variant`. Both forms of `qb::ask` now return the
  exchange itself as an awaitable -- `qb::ask_operation<E>`, `qb::ask_emplace_operation<E, Args...>`
  -- a prvalue built into the caller's frame that holds the context, the target, the request (or
  the constructor arguments) and the timeout, engages the `ask_awaiter` in place at
  `await_suspend()` and hands the reply over with one move. Nothing is sent until it is awaited
  (the laziness of `task` is kept) and a cancelled scope sends nothing, throwing `cancelled_error`
  at once. Source-compatible: the operation converts implicitly to `task<E>` (rvalues), so
  `task<E> t = qb::ask(...)` and `calls.emplace_back(qb::ask(...))` behind
  `when_all(std::vector<task<E>>)` keep compiling, and the variadic `when_all` / `when_any` / `race`
  and `coro_with_timeout` take it directly (a `detail::to_task` normalisation); only code that
  names the return type as exactly `task<E>` in a concept or a `decltype` sees the change.
  Measured control `7296ac8d` vs candidate, one quiet session per host, same-length executable
  paths: the ask-cost probe's round trip 45.2 -> 35.6 ns on WSL2 g++-14 (the ask mechanics above
  a bare push/reply 21.5 -> 12.4 ns, -43 %) and 64.0 -> 48.5 ns on Windows/MSVC 19.51
  (33 -> 16 ns above push, -51 %); qb-vs-others `savina/bank-transaction` 136 -> 97 ns
  per unit 1c-spin (-29 %), 141 -> 99 1c-park (-30 %), 82 -> 73 2c-spin (-12 %), 84 -> 73 2c-park
  (-12 %) on WSL2 and 229 -> 161 (-30 %), 232 -> 163 (-30 %), 142 -> 106 (-25 %), 143 -> 109
  (-24 %) on Windows, 12 interleaved launches per cell, every distribution disjoint; `dev/bench`
  ask-roundtrip same-core 5.5 -> 5.1 ms, cross-core 14.5 -> 14.3; the ask-free anchors and every
  ask-free cell that moved in a grid pass re-censused flat on both hosts. The bank-transaction
  harness itself detected the emplace form through a concept keyed on the exact `task<Deposit>`
  return type and, with the candidate, fell back silently to the by-value form wrapped in a task
  (+17 % on every config): it now detects by callability and returns what `qb::ask` returns -- the
  very concept shape the documentation now warns against. `request-operation` pins every shape of
  the new type against the running engine.
- **The actor object lives in a per-thread size-class arena (Huly QB-212, point 1).** After the
  3.2 registry work the actor object's own `new` / `delete` was the last heap traffic of an actor
  lifetime -- exactly one `malloc` per actor, counted -- and on qb-vs-others' `savina/fib` (57 312
  lifetimes per window) that pair was 27.8 % of the core on WSL2 g++-14 of a 124 ns lifetime, 179 ns
  on Windows/MSVC whose heap is slower still. `qb::Actor` now declares class-level `operator new` /
  `operator delete` (the usual sized, the aligned and the placement forms) over
  `qb::allocator::thread_arena`, a new thread-private allocator: 16-byte size classes up to 1 KiB
  with LIFO reuse per class, bump allocation from a 64 KiB first chunk then 2 MB `slab_cache` slabs
  (huge-page-backed and prefaulted on Linux, kept mapped process-wide when a thread gives them
  back), constant-initialised thread-local state so the hot path pays no TLS init guard, and a
  teardown at thread exit that returns the slabs only when nothing is live -- a thread that exits
  with a live block orphans its chunks on a reachable, counted list rather than recycle them. An
  actor is created and destroyed on one thread by construction, so the arena needs no lock, no
  atomics and no cross-thread free path. Larger or over-aligned actor types fall through to the
  global allocator; a derived class that declares its own operators keeps them (the pool hook);
  `qb::allocate_actor<T>` stays the construction hook. Measured against `develop` in one quiet
  session per host, 12 interleaved launches, fib 1c-spin: 185.3 -> 127.2 ns (-31 %) on Windows/MSVC 19.51 and
  129.2 -> 99.1 ns (-23 %) on WSL2 g++-14, the four fib cells all in that band (-22 to -35 %) and the other
  seven shapes inside their spread; `dev/bench`'s actor cells -0.2 to -4 % against the same control
  (the grids, censuses and the bench record are under qb-vs-others' `results/<host>/
  qb-branch-perf-actor-arena/`). Pinned by the unit `thread-arena` (rounding, LIFO reuse, the
  large and over-aligned fall-throughs, growth from the first chunk to slabs, the exit teardown
  with and without a live block) and the engine `actor-arena` (a burst of 8000 `addRefActor`
  lifetimes is a burst of arena blocks whose slabs return when the worker exits; an `alignas(64)`
  actor stays aligned and unpooled; a 2 KiB actor falls through; a class with its own operators
  keeps them).

- **A parked core meets a timer under a millisecond under a millisecond, on Linux (Huly
  QB-196).** The park of a core that owns io watchers is `ev_run(EVRUN_ONCE)` capped at
  `latency`, and its wait went through `epoll_wait`, which takes whole milliseconds and which
  libev rounds UP -- so a `latency` of 100 µs parked a full millisecond, and a 200 µs
  `qb::io::async::callback` on an otherwise idle core fired at the millisecond. Measured with
  qb-vs-others' `parked-timer-wake` probe on WSL2 g++-14 (Linux 6.6): a 100 µs timer on a parked
  core 1010 µs late at p50, a 1 ms one 110 µs late, a 5 ms one reached through 1 ms parks 357 µs
  late, against 0.1 µs on a spinning core. qev's epoll backend now asks the kernel in nanoseconds
  where it can -- `epoll_pwait2` (Linux 5.11, glibc 2.35), honoured to the thread's timer slack of
  50 µs, probed once per loop with an older kernel keeping `epoll_wait` -- and the same probe,
  re-run against `develop` in one session, says what the timer costs now (the figures are in
  qb-vs-others' `docs/TUNING.md` §19); the non-blocking pass keeps `epoll_wait` and its measured
  floor. The
  fact the issue was filed on -- a Windows park capped at the 15.6 ms system tick -- was NOT what
  the measurement found: with the box's timer resolution read at 15.625 ms, a 1 ms wepoll wait
  returned in 1.0–1.5 ms at p50 and 2.4 ms at p99, `timeBeginPeriod(1)` changing nothing (the
  kernel's waits are tickless; its coalescing is the +0.5–1.5 ms), and a parked core woken by a
  socket paid 65–190 µs, deeper the longer its CPU had been idle -- the CPU's idle-state exit, the
  same on qb at axis N and on `develop` in an interleaved A/B, so no regression since §10. Windows
  and io_uring keep the millisecond wait; `CoreInitializer::setLatency` and the tuning guide now
  say so. Pinned by `core-park-wake`
  (`ASubMillisecondTimerFiresUnderAMillisecondOnACoreParkedInItsLoop`, a SKIP where the libc,
  the kernel or the backend cannot express it) and by qev's `test-loops` (`test_epoll_ns_wait`,
  whose negative control -- the nanosecond path switched off -- fails it at 1058 µs).

- **`ActorHandle::ready_async` is event-driven (Huly QB-62).** The waiting coroutine is resumed by
  the core pass that ends the child's activation -- after the child's stashed events have been
  replayed, so the child is caught up when the parent runs -- instead of polling `ready()`
  through a 1 ms cancellable sleep, a timer armed and disarmed a thousand times a second. A child
  whose async init FAILS (`co_return false`, a throw, the activation deadline, a kill while
  Activating) is reported the pass it fails, where the poll only ever reported it through the
  waiter's own timeout. The awaiter (`detail::activation_awaiter`) has the shape of
  `ask_awaiter`: an intrusive waiter node (`detail::activation_waiter`, linked by
  `activation_wait` into the core's Activating entry of the target and fired -- unlinked first --
  by whichever path ends the activation), a `request_deadline` in the core's own clock for the
  timeout (no `ev_timer`), the actor scope's embedded cancel hook for a kill of the waiter; an
  already-active child or an invalid handle answers without suspending. An Activating entry never
  disappears with a linked waiter (its destructor detaches, its move transfers the list).
  `qb-core-test-system-init-ready-async`: nine cases, including the resume within two passes of
  the init completing. Measured level on both hosts (qb-vs-others
  `results/*/qb-branch-batch-quick-wins-3/`), after one lesson: the batch's two cold bodies placed
  BEFORE the hot ones in VirtualCore.cpp and Actor.cpp read +2 % on savina/ping-pong 1c on g++
  (quartiles separated) for code the ping-pong never calls; at the end of their files, +0.1 %.
- `llm/qb.llm.md` carries, with the rules an agent reads before writing code, the invariant that
  `getService<T>()` is the one lookup that is not phase-gated -- a service still in its async
  `onInit()` and one killed but not yet reaped are handed out, by design -- so `push` it an event
  rather than read its state (Huly QB-66).
- **`__workflow__` reaches `listener::current` once, not three times a pass (Huly QB-199).** It
  is an inline thread_local with a non-trivial constructor, so g++ routes every access through its
  TLS wrapper (the init guard, `__tls_init`): 2.2 % of savina/ping-pong 1c for `has_work()` /
  `run()` / `nb_invoked_event()` on every pass, plus the idle path's own. One reference taken at
  the top of the loop — the object lives for the thread, and the loop is the thread. Measured
  alone against `develop` on WSL2 g++-14 (twelve interleaved rounds, one quiet session, 60 s of quiet after the last build):
  ping-pong 1c **23.1 → 22.8 ns (−1.4 %, quartiles separated)**, `push` 24.03 → 24.04 and
  `pass-cost` k = 1 12.28 → 12.31 (level); every other cell level. MSVC, which initialises TLS at
  thread start, level everywhere (ping-pong 1c 31.4 / 31.5). Found by the QB-198 investigation — the dispatch loop
  prefetching the actor of an event ahead on a core serving a population, which hid the miss it
  targeted (savina/bank-transaction 1c −3.6 %) and cost everything cheaper (+6 % on a 5 ns event
  with its gate closed, +21–25 % on a hot population of 512–1 024 actors): the out-of-order engine
  already overlaps the misses of a dozen short, predictable handlers, and no cheap gate tells a
  long unpredictable one from them. Measured on the new `dispatch-population` probe (qb-vs-others)
  and not shipped; the batch test it produced (`messaging-dispatch-batch`: one batch mixing live
  destinations, an emptied slot, a broadcast, a never-assigned sid and a mid-batch kill, delivered
  in one pass) stays.
- **Per-actor lifecycle log lines are VERBOSE, not INFO.** `New <actor>`, `Delete <actor>`,
  `Actor(<id>) subscribed to <Event>` / `unsubscribed to`, `activating` / `activated` and the
  destroyed-with-pending-coroutines line moved from `QB_LOG_INFO` to `QB_LOG_VERB`; the per-core
  `Init Success` / `Stopped normally` lines stay at INFO. A release build (`QB_WITH_LOGGING=ON`,
  default; level INFO under `NDEBUG`) wrote nine lines to `./qb.1.log` for every actor created —
  `perf` put nanolog's encoder, its writer thread and the `ostream` behind it at the top of the
  savina/fib profile once the table growth above was fixed: **178 ms → 28 ms** per repetition at one
  core (CAF 66 ms, raw-thread floor 1.7 ms on the same host), and a real application creating actors
  at that rate paid the same — shipped **3.1.0** measured in the same quiet session at its defaults
  is **159 ms** per repetition on WSL2/g++-14 and **459 ms** on Windows/MSVC (515 819 lines, 60.9 MB
  of `qb.1.log` per repetition, counted) where this line measures 7.6 and 10.5 ms.
  `qb::io::log::setLevel(qb::io::log::Level::VERBOSE)` shows them again.

- **The per-core actor registry is a dense vector, and the kill queue is a vector too.**
  `VirtualCore::ActorMap` was `qb::unordered_map<ActorId, std::unique_ptr<Actor>>` and
  `_actor_to_remove` a `qb::unordered_set<ActorId>`; every actor lifetime paid two hashed inserts,
  two hashed erases, a node `malloc`/`free`, and every `findActor` / `isActorAlive` / pump lookup a
  hashed probe. The registry is now `std::vector<std::unique_ptr<Actor>>` indexed by the id's
  16-bit service slot (`__actor_slot__(id)` is an index plus an id compare, so a recycled slot
  never answers for its previous tenant), grown by doubling and capped at `ServiceIdPool::kBits + 1`,
  with `_actor_count` as the live count; `killActor` is one `push_back` (an actor's `kill()` now
  returns early once `_alive` is false, so an id is enqueued at most once and the queue needs no
  set semantics), and `_dying_with_frame` keeps the set it needs. The router's `subscribe` also
  drops a `dynamic_cast` per subscription: `_registered_events` is keyed by the event's type id, so
  the entry it finds IS an `EventResolver<_Event>` and a `static_cast` says the same thing without
  the RTTI walk. Measured on the same quiet Linux session (WSL2 Debian, g++ 14.2 `-O3`, two pinned
  cores), savina/fib n=23 — 57 313 actors created and destroyed inside one window — went from
  **15.4 ms to 8.34 ms** per repetition (p50 of 9, three interleaved A/B runs each within 1 %; CAF
  1.1.0 37.4 ms, raw-thread floor 3.53 ms on that session), and a static-topology shape
  (savina/chameneos) is unchanged at 10.8 ms. Suite green on Linux release, ASan and TSan (191/191).
  `VirtualCore::ActorMap` is no longer an example of the node-map pointer-stability contract
  (readme `containers.md`), because it never needed it: the actor lives behind its `unique_ptr`.

- **An actor's coroutine counter is allocated on its first `spawn`, not in its constructor.**
  `Actor::active_coroutines_` (the census the RAII guard decrements after the actor is gone — a
  `shared_ptr<atomic<size_t>>` when this landed, `detail::coro_census_ref` since the entry below)
  was a `make_shared` in every `Actor::Actor()` and a release in every
  destructor, whether or not the actor ever spawned a coroutine. Measured on savina/fib (one
  short-lived actor per node, none of them spawning) that pair was ~30 % of an actor's lifetime
  cost. It is now created by `__ensure_coro_counter__()` on the first `spawn()` /
  `spawn_detached()`, like `_coro_scope` already was, so the hot path is one predicted-not-taken
  null check before the `fetch_add`. savina/fib n=23 on Linux/g++-14 goes **8.34 ms to 7.3 ms** on
  two cores and **14.9 ms to 11.3 ms** on one; `has_active_coroutines()` and
  `active_coroutine_count()` answer `false` / `0` for a counter that was never allocated. Suite
  green on Linux release, ASan and TSan (191/191).

- **The five default events dispatch through the actor registry, not through per-type handler
  tables.** `KillEvent`, `SignalEvent`, `UnregisterCallbackEvent`, `PingEvent` and `RequireEvent`
  (`qb::default_events_t`) cost every actor five `key_table` inserts at construction and, at
  removal, a walk of EVERY resolver on the core to erase them — five tables of 65 536 × 32-byte
  slots per core whose key set was exactly "the live actors", which `VirtualCore::ActorMap` already
  is. `perf` on savina/fib (57 312 actor lifetimes per repetition, one core) put `registerEvent`
  × 7 at ~29 % and `unregisterEvents` at ~12 % of a 200 ns lifetime. `registerEvent<E>` for a
  default `E` now stores a dispatch pointer in the actor itself (`Actor::_default_on[k]`, a
  non-virtual trampoline that recasts to the registering type and checks `is_alive()`), and
  `VirtualCore` installs one `DefaultEventResolver<E>` per default event into its router
  (`router::memh::install`, new), which answers a unicast from `__actor_slot__(dest)` — the bounds
  check and id compare every lookup already pays — and a broadcast from a snapshot of the registry,
  so a handler that spawns actors cannot invalidate the walk. `memh::unsubscribe(id)` walks only the
  resolvers that own handlers (`_owning`), which is what makes `unregisterEvents` targeted; an
  installed resolver declares `owns_handlers = false` and `subscribe<E>()` on its type asserts
  rather than recasting it. Every contract the tables gave is pinned by
  `qb-core-test-system-default-event-registry`: a pushed default reaches the base handler of an
  actor that never mentioned it; a derived class that re-registers one REPLACES the base handler
  (the supervisor pattern); `unregisterEvent<E>` and `qb::no_default_events` both drop the event
  silently; a broadcast reaches every live actor and not one spawned by a handler during it; a
  `ServiceActor` is reached through the same slot. Measured in one quiet session per host, 9
  repetitions + 2 warmup, `develop` `e814df06` → this line, p50 per repetition: savina/fib
  **6.96 → 5.21 ms** at two cores and **10.98 → 8.48 ms** at one on WSL2 Debian/g++-14 (−25 % /
  −22 %; a second pass 5.31 / 8.62), **10.18 → 7.03 ms** and **15.73 → 11.03 ms** on
  Windows/MSVC 19.51 (−31 % / −30 %; second pass 7.10 / 11.48); savina/chameneos, which creates
  its 101 actors outside the window, is unchanged within its spread on both hosts (10.7 / 6.5 ms
  WSL2, 12.2–13.4 / 7.1 ms Windows). `qb::no_default_events` is therefore a semantic choice now,
  not a saving. New public names: `qb::default_events_t`, `qb::default_event_index<E>` (−1 for
  any other type; cvref stripped; a type DERIVED from a default event is its own event type),
  `qb::is_default_event<E>`. Suite green on Linux release (371/371), ASan+UBSan and TSan (192/192),
  Windows/MSVC release (188/188).
- **Google Benchmark floor is 1.9.5** (`QB_BUILD_BENCHMARKS=ON` only): the pinned fetch moves
  `v1.9.2` → `v1.9.5`, and a system package is accepted only from 1.9.5 — the release that made
  `benchmark::Benchmark` public. The benchmark sources name that public type; until now they
  named `benchmark::internal::Benchmark`, which 1.9.5 deprecates, and the benchmark targets
  carried a `-Wno-error=deprecated-declarations` / `/wd4996` exemption so that a 1.9.5 system
  package and a 1.9.2 fetch could both compile (19 warnings per build on a 1.9.5 host). The
  exemption is gone: `-Werror` applies to benchmark targets exactly as it does to tests. A host
  whose system package is older falls back to the fetch, as before.
- **The reference `Actor::push` / `Pipe::push` / `allocated_push` returns is valid until the
  handler or callback that obtained it returns** — across any number of further pushes to the
  same core — where it used to die at the very next event queued to that destination core. The
  event pipes were one contiguous `allocator::pipe` per destination core: growth `memcpy`d
  everything already queued and compaction `memmove`d it in place, which is what invalidated
  the reference, and what cost a one-core burst of 1 M events 64 MB of copying plus ~26 600
  minor page faults per run re-touching each doubling (the cliff between 100 k and 300 k
  messages in `qb-vs-others`). With `segmented_pipe` nothing queued ever moves, so the reference
  holds until the engine consumes the event between handlers. Code written to the old rule is
  still correct; what remains forbidden is holding the reference across a coroutine's
  `co_await` or in a member. Pinned by `SegmentedPipeContract.*` (unit) and
  `PushReferenceStability.*` (through the engine, same-core, cross-core and under growth).
- **Event pipes allocate nothing until their first push, and the per-core pool holds the high
  water in 2 MB slabs** (`segment_pool::shrink()` returns whole idle slabs to the cache,
  `slab_cache::trim()` returns the cache to the OS). Every core used to allocate 256 KB eagerly
  for each of its N + 1 pipes — 68 MiB at rest on 16 cores — and each pipe doubled on its own,
  so the peak was 2–3× the largest burst and never came back. A consumed segment is the next
  one a push grows into, still warm in cache. Slabs, not `malloc`, because the A/B measured
  where the residual went: with segments from the heap a fresh engine's 1 M-event one-core
  burst still took 15 640 minor page faults — every 4 KB of every segment — which on WSL2 was
  ~15 ms of a 20 ms run; a slab is faulted once per 2 MB, in the kernel, and never again for
  the life of the process.
- **The receive loop reads an event's width once, before its handler runs, and the pool
  staggers its segments.** Segments carved on a fixed stride out of aligned slabs all start at
  the same offset within a 4 KB page, so item `k` of the pipe being drained and item `k` of the
  pipe being filled share their low twelve address bits — and a reply IS a byte copy of the
  received event into the outbound pipe at the same index. The loop then re-read
  `bucket_size` from the event to advance, a load trailing a store to an address the core
  cannot tell apart from it until the store commits (Intel's 4K aliasing); measured on
  `savina/big` at one core, that one stall per event doubled the run against the malloc-laid
  pipes it replaced (52 → 107 ms per rep, that reload alone 12% of the samples). The width is
  now read once, ahead of the handler, and `segment_pool` gives the `i`-th segment it carves a
  stagger of `(i * 27) % 64` cache lines so consecutive segments — the swap pair of a core —
  never share a page offset, which also covers a handler that touches the event after
  `reply()`. The stride is 27 and not 1 because a one-line stagger moves the store onto the
  NEXT event's load for one-line events, measured at +8% on the same benchmark. The receive
  loop is driven by `front()` alone — a range that is empty exactly when the pipe is — rather
  than testing `empty()` before and after each range. Same-core round trips end up faster than
  before the segmented pipe (Linux/g++-14, median of 5 interleaved launches: big 52.7 → 52.2 ms,
  ping-pong 67.7 → 64.2 ms; ten-launch census, ns per message: thread-ring 37.7 → 35.6 at one
  core and 110.6 → 105.5 across two, big 21.9 → 21.4). Windows/MSVC keeps its one-core
  ping-pong level within 1% (77.2 → 78.0 ns per round trip, median of 24 interleaved launches,
  distributions overlapping) while every burst cell there is 2–4× faster.
- **The `latency > 0` park handshake is race-free.** `Mailbox::wait()` was
  `cv.wait_for(lk, latency)` with no predicate and `notify()` signalled without the mutex, so an
  enqueue landing between the consumer's empty drain and its registration on the condition
  variable was never seen and the core slept the whole latency. Measured on a two-core ping-pong
  at 300 000 messages: 246–293 lost wakeups on Linux (1 ms each) and 48–2849 on Windows, where
  MSVC's `wait_for` rounds up to the 15.6 ms scheduler tick. The handshake is a Dekker pair over
  a cache-line-aligned `_parked` flag with `seq_cst` fences on both sides, the producer taking
  the mutex before it notifies and the consumer waiting on `has_data()`. At latency 0 `wait()`
  returns at once and `notify()` is only its fence.
- **`Mailbox::notify()` issues its `seq_cst` fence in spin mode too.** On x86 that fence is an
  `mfence`, which drains the producer's store buffer, so the event just enqueued becomes visible
  to a spinning consumer now rather than whenever the buffer flushes. Measured on a two-core
  ping-pong (interleaved A/B on a quiet host, p50 of 7 runs): Windows/MSVC 296–309 ns per
  round-trip without it and 259–263 with it, where the spinning cell had been slower than the
  parking one (256–272); Linux/g++-14 204–219 → 205–208, with the worst run falling from 295 to
  215 ns. Bulk single-producer throughput (`BM_Multi_Producer_Consumer`, 1M events) is unchanged
  at 18.6 M msg/s. arm64 is unmeasured.
- **A core no longer parks over its own pipe.** An actor pushing to itself from a callback moved
  no counted event, so a parked core delivered that push after `latency`; the idle test now also
  requires the self-core pipe to be empty.
- **`VirtualCore` polls libev only when the loop has work**, instead of on every pass once the
  core had ever touched a coroutine or registered a handler.
- **An idle `latency > 0` core that owns io watchers parks INSIDE its io loop, not on the
  mailbox's condition variable.** A parked core used to be deaf to its own loop: a readable
  socket, an accepted connection or a due `qb::io::async::callback` was answered only when the
  `latency` timeout expired — measured p50 923 µs at `latency = 1 ms` and 9.96 ms at 10 ms on
  Linux, 0.9–1.2 ms at 100 µs / 2.2–2.8 ms at 1 ms / 15.6 ms at 10 ms on Windows, where MSVC's
  `wait_for` lands on the 15.6 ms scheduler tick, for a socket that was readable within
  microseconds (qb-vs-others audit, axis N, `tools/probes/parked-io-wake.cpp`). With io watchers
  active the core now parks in `listener::run_once_for(latency)`: the socket or timer ends the
  park through the backend poll, and an event from another core ends it through the mailbox's
  `notify()`, which calls `listener::wake()` when the parked side has published its loop
  (`Mailbox::attach_loop()` at core start, withdrawn by `detach_loop()` on exit; the producer
  re-reads the park state under the mailbox mutex, so the pointer it dereferences is never a
  dead core's — the `Park::Loop` announce is a release store and that re-read an acquire, the
  pair ThreadSanitizer asked for between `eventfd()` in the wake pipe's creation and its first
  write). Same cells, after: 31 µs p50 on Linux, 24–27 µs on Windows — the busy-poll floor plus
  one wake; a core that really slept 2 ms pays the OS wake on top (46–51 µs Linux, 62–135 µs
  Windows), the floor every framework pays once it sleeps (qb-vs-others `docs/TUNING.md`
  §8.2). A core with no io watchers keeps the
  condition-variable park, and `Main::stop()` is seen at the next pass on either path, so a
  loop park ends within `latency` of it exactly as the cv park did. Pinned by
  `core-park-policy` (past the spin floor the core parks inside its loop and an io timer fires
  at its own delay; a loop park is capped by the latency and sees stop) and `core-park-wake` (a
  readable socket ends a loop park, and a cross-core push ends both a loop park and a cv park,
  each in far less than `latency`, the process CPU time proving the core was parked rather
  than polling).
- **The core's pass costs less, and every event it carries costs half.** Measured with a
  new qb-vs-others probe (`tools/probes/pass-cost.cpp`: one actor, k self-event chains, no
  tick, no clock inside the window) on i9-12900K / WSL2 g++-14, a pass carrying one event was
  **14.5 ns** and each further event in the same pass **8.9 ns**; they are **12.9 ns** and
  **4.2 ns** now. Five things, each kept only after the probe moved:
  - `VirtualCore::__receive__` walks the self pipe **in place up to a fence** (`segmented_pipe::mark()`,
    `front(fence &)`, `pop_front(fence &)`) instead of swapping a second pipe in: a handler's
    same-core push lands behind the fence and is the next pass's event, exactly as before, but
    the six loads and six stores of the swap are gone and the handler's first push no longer
    waits on the `_wcur` the swap had just written — the longest dependency chain of a
    one-event pass. `_mono_pipe` / `_mono_pipe_swap` are one `_self_pipe`.
  - `__getPipe__` is one indexed load off the core (`_pipe_of_core[CoreId]`, 2 KB per core,
    resolved once at construction) instead of the engine's core set, its dense-index table,
    the pipe vector's data pointer, then the pipe — four dependent loads on every push from the
    user's TU; `segmented_pipe::allocate_back_slow` is out of line (`QB_NOINLINE QB_COLD`), so
    the fast path of a push is a leaf that saves no callee-saved register.
  - `__flush_all__` is an inline scan of the peer pipes that enters the drain
    (`__flush_pipes__`, the former body) only when one holds events — nothing at all on a
    one-core engine, where the drain's prologue and pipe walk were 6 % of a pass.
  - `listener::has_work()`, `run()` and `run_once_for()` read the loop's active and pending
    counts inline through qev's new `ev_active_count_addr()` / `ev_pending_count_addr()`
    (read-only aliases into the loop, taken once) instead of two calls into libqev plus a loop
    over the priorities on every pass; `router::semh::route` keeps the broadcast walk out of
    line (`route_broadcast`), so the unicast path — every event of a ping-pong — no longer
    carries its snapshot vector's register pressure; `key_table::find` bounds-checks against a
    cached slot count rather than a pointer difference divided by a 24-byte slot.
  Measured on qb-vs-others in one quiet session per host against `develop` `c42abddf` (9 + 2,
  CPUs 0,2, p50): WSL2 / g++-14 ping-pong 1c-spin **28.7 → 22.6 ns** per round trip (−21 %),
  thread-ring 1c-spin 21.1 → 17.2 per hop, fork-join 2c-park **11.1 → 8.4 ns** per message
  (−25 %), big 1c-park 22.5 → 18.5 (−18 %), counting 1c-spin 8.9 → 8.0, ping-pong 2c-park
  212.8 → 199.6 (−6 %) and 2c-spin 209 → 200 / 211; `dev/bench` `BM_PINGPONG` 64 actors / 1
  core **26.5 → 21.3 ns** (−20 %), `Mono_PingPong` 63.7 → 58.5, the one-core pipeline 32.2 →
  29.9. One cell moves the other way and is recorded as such: thread-ring 2c-spin / 2c-park
  **+1 to +5 %** across three interleaved censuses, bisected to the flush scan alone — a
  waiting core's idle pass is ~2 ns shorter, and the 100-actor ring's cross-core hop, unlike
  the two-actor ping-pong's, is slower for it (the same sensitivity QB-180 measured: the idle
  spin pass paces the cross-core exchange). Kept, because undoing it costs 0.5 ns on every
  one-event pass and 3 ns on a four-event one; the idle-pass pacing is an axis of its own.
  Windows / MSVC 19.51, same protocol: the probe's one-event pass **20.4 → 15.6 ns** (−24 %),
  ping-pong 1c-spin **41.4 → 30.6** (−26 %), thread-ring 1c-spin 22.7 → 18.5 (−19 %), big 1c
  −8 / −12 %, ping-pong 2c-park 260 → 246 / 230, thread-ring 2c +2 to +5 % (the same residual);
  `dev/bench` `Mono_PingPong` 76.6 → 66.4, the one-core pipeline 42.7 → 34.6 (−19 %), the 8 × 8
  pipeline 263.5 → 228.1 (−13 %), `BM_PINGPONG` 64 actors 29.4 → 26.5. Suites: WSL2 release /
  ASan+UBSan / TSan 192/192, the Windows full gate.
- **A pass with nothing for the loop to do does not run the loop (qev 5.1.0 `ev_now_set`,
  `ev_timer_next`, `ev_timer_count_addr`, `ev_wake_pending_addr`; Huly QB-190).** Once the poll was
  on a cadence, what a non-blocking pass still paid was `ev_run` itself — its clock read, the timer
  heap, the pending walk, ~22 ns on g++-14 and ~31 on MSVC — on every pass of every core that held
  one far timer (a `sleep`, a retry, a keep-alive) or one quiet socket, to find nothing. The
  listener now asks the loop inline before calling it: a pending event, a wake an `ev_async_send`
  from another thread left while no pass was blocking, a poll the cadence is due to make, or a
  timer within reach — and a pass with none of the four does not enter the loop. "Within reach"
  is judged on the CPU's counter, like the cadence: the listener anchors each reading of the
  loop's clock against `tsc_ticks()` and estimates now as the anchor plus the counter's advance
  (a 0.1 % rate margin, 2 ms of slack, a fresh anchor every second at most), so a deadline beyond
  the estimate costs no clock read, and one within it costs the precise read — which is then
  handed to the loop (`ev_now_set`) so the pass that fires the timer reads no clock of its own. A
  timer is never judged against the estimate, only against a real reading; precision is the
  clock's, as before. Measured with the `io-pass` probe's new `timer` shape and its `pass` shape
  (one pinned core, five alternations, quiet hosts): a busy pass with a far timer **36.6 → 26.3 ns**
  on WSL2 g++-14 (−28 %), a pass with a quiet socket between two polls **48.0 → 27.5** (−43 %),
  against 12.2 for a plain pass; the byte's wake latency, push, the timed ask and the no-watcher
  pass level. MSVC: __MSVC__. What a raw `ev_timer` user must know follows from it: a loop that
  runs only when something is due has a stale clock the rest of the time, so
  **`event::timer::start()` / `again()` refresh the loop's clock before every arm** (~17 ns, the
  `ev_now_update` `sleep`, `callback` and `with_timeout` already made; the C-level
  `ev_timer_start` keeps libev's contract and leaves the refresh to the caller, as the QUIC
  endpoint's arm now gets through the wrapper). Tests: `tests/io/unit/async/listener-timer-gate.cpp`
  (a far timer costs no loop pass — a thousand passes, zero iterations; a timer within reach fires
  on the first pass after its deadline; the loop's clocks stay consistent across supplied passes;
  a pending event, a wake from another thread and a byte at the cadence's next poll each run the
  loop; an `event::timer` armed after 30 ms of skipped passes fires 20 ms later where the raw C arm
  fires it early — each mechanism disabled in turn is rejected), the raw-fd fixture shared with the
  cadence test (`tests/io/shared/raw_fd_fixture.h`), qev's `test_now_set` / `test_timer_next` /
  `test_wake_pending` (floor 35 → 48). Found on the way, in qev (Huly QB-195): on Windows the
  `QueryPerformanceCounter` clock of QB-193 had never been compiled in — libev's "misconfiguration"
  block forces `EV_USE_MONOTONIC` to 0 wherever `CLOCK_MONOTONIC` is undefined, and MSVC defines it
  nowhere — so the loop's "monotonic" time was the precise system time, stepped by every wall-clock
  adjustment; the block exempts Windows now, and a timer pass reads 31.5 → 28.6 ns there.
- **A core polls a quiet socket on a cadence, not on every pass (qev 5.1.0 `EVRUN_NOPOLL`, Huly
  QB-191).** A core that owns one socket ran the backend poll — `epoll_wait(0)`, wepoll's IOCP wait,
  `kevent` — on EVERY pass, and on a quiet socket every one of those calls returned nothing: with
  the pass at its floor an io pass cost **124 ns against 12 for a plain pass** on WSL2 g++-14
  (the poll ~80, the rest of `ev_run` ~22), **275 against 16 on MSVC 19.51** (the IOCP wait
  ~245). The listener polls on a cadence now: on every pass while the loop is HOT (the previous
  pass's poll reported a ready fd — read inline off qev's new `ev_io_fed_addr()`, so a burst
  stays at poll latency) and otherwise once per `CoreInitializer::setIoPollInterval` (1 µs by
  default; zero = every pass, the 3.1 contract), measured on the CPU's own counter
  (`qb::tsc_ticks`, ~5 ns, calibrated once against `mono_now()`). The passes in between run
  `ev_run(EVRUN_NOWAIT | EVRUN_NOPOLL)`: timers, periodics and pending events exactly as before,
  no backend call. A blocking pass — `run_once_for`, a park — always polls (there the poll IS
  the wake), and the listener's own default stays "every pass", so a program that drives
  `run(EVRUN_NOWAIT)` itself keeps one call, one poll; a `VirtualCore` opts its listener in at
  thread start. Measured with the new `io-pass` probe (qb-vs-others, one pinned core, a loopback
  TCP pair, five alternations): a pass with a quiet socket **124 → 48.5 ns** on g++ (−61 %),
  **275 → 83** on MSVC (−70 %); the byte's wake latency on that socket p50 3.36 → 3.93 µs on g++
  (half the interval, as designed; p99 level) and 17.7 → 18.9 on MSVC (inside the spread; the
  same binary with the interval set to 0 reads the control on both hosts); push, the timed ask
  and the no-watcher pass level. Tests: `tests/io/unit/async/listener-io-cadence.cpp` (the knob;
  every pass by default; inside the interval the poll is skipped and due it runs; a delivery keeps
  the loop hot for the next pass; timers and fed events ignore the cadence; a blocking pass
  always polls — each mechanism disabled in turn is rejected; the fixture is a pipe on POSIX and
  a loopback TCP pair through wepoll on Windows, where the case waits for the kernel to report
  the byte readable before the pass it counts, since AFD does not make a loopback send readable
  synchronously), `core-io-poll-interval.cpp` (the initializer's value reaches the core's
  listener, zero means every pass, a millisecond is 500–2000× a microsecond in the counter's
  ticks), qev's `test_nopoll` (unconditional floor 32 → 35) and its wepoll twin — writing which
  found that qev's wepoll suite had never measured wepoll at all (Huly QB-194: a raw `SOCKET`
  as fd, every case green on `fd_kill`'s `EV_ERROR`). Not done here, recorded: the `EVRUN_NOPOLL` pass still costs the loop's clock read
  and bookkeeping (~22 ns of the 48); skipping `ev_run` altogether when no timer is due needs the
  earliest deadline and the loop's clock readable inline, the next cut with QB-190.
- **A request timeout is a deadline in the core's own clock, not a libev timer (Huly QB-189).**
  Every timed `ask`, `ask_stream::next()`, `ping` and `require` armed an `ev_timer`: an
  `ev_now_update` and a heap insert to arm, a heap remove to disarm, and — the part that cost —
  a referenced active watcher for the whole wait, so `listener::has_work()` stayed true and
  EVERY pass of the core ran `ev_run` for the one request in flight (22 ns a pass on g++ once
  qev's pass reached its floor, 31 on MSVC with a precise clock). The deadline is now an
  intrusive node in the awaiter, linked into the core's `deadline_list` (a `VirtualCore`
  member, sorted by deadline, a tail insert for the equal-timeout common case, O(1) unlink on
  reply, cancel or teardown), and the pass checks it: a member load when nothing is armed; when
  something is, a COARSE clock read first (`CLOCK_MONOTONIC_COARSE`, `GetTickCount64`,
  `CLOCK_MONOTONIC_RAW_APPROX`: the scheduler tick, ~3–5 ns) and the precise `mono_now()` only
  within one tick of the earliest deadline, so a timeout keeps the sub-microsecond precision it
  had and a busy core pays ~5 ns a pass for it instead of a full loop run. An idle pass hands the
  list the reading it already makes for the park policy, and a park is bounded by the earliest
  deadline (`Mailbox::wait(cap)` / `wait(listener &, cap)`: the loop holds no timer for the
  request any more, so neither park may outlast it). The loop is out of the request path
  entirely — no watcher, no `ev_run`, `has_work()` false on a core whose only "watcher" is a
  pending request. Measured (`ask-cost`, one core, five alternations, i9-12900K): a
  `co_await qb::ask<E>()` with a 500 ms timeout **111.6 → 67.8 ns** on WSL2 g++-14 (−39 %),
  **157.1 → 90.1** on MSVC 19.51 (−43 %, and back under the 124 it read before the Windows
  clock became precise), a one-chunk timed `ask_stream` 173.6 → 131.3 / 354.8 → 301.9; the
  untimed ask 45.5 → 45.9 (ten launches, inside its spread), push and the one-core pass level,
  `savina/bank-transaction` 2c 83.0 → 80.9 / 1c 142.9 → 144.8, ping-pong 2c 159.5 → 160.3 (ten
  launches each: the per-pass gate is invisible). The list was first a thread_local read
  out-of-line, then inline: the call cost ~0.5 ns on every pass on g++ (`push` 23.3 → 24.4) and
  the inline TLS read ~1 ns on MSVC (`push` 31.6 → 33.6, four dependent loads), which is why it
  is a core member. Tests (`tests/core/system/coroutine/ask-deadlines.cpp`, eight): a timeout
  fires with **no libev watcher** active and leaves the list empty; a thousand replied asks arm
  and disarm with zero watchers; deadlines fire in deadline order, not arming order; a core
  that is never idle (an event moves on every pass) fires within two passes of the deadline,
  counted in passes because a loaded host deschedules threads; a one-nanosecond timeout fires
  on the NEXT pass and chains; a kill mid-wait cancels and disarms (a lingering actor keeps the
  core alive so a stale node would be fired into); a parking core wakes for the deadline in
  both park shapes. Each mechanism disabled in turn is rejected (the park bound: both parking
  cases read 200 ms; the busy-pass check: the busy case fires only when its ticks stop).
- **The loop's non-blocking pass at its floor, and the evpipe no longer re-enables the poll after
  the first park (qev 5.1.0, Huly QB-188).** The `ev_run(EVRUN_NOWAIT)` a core with one active
  watcher runs on every pass still read the clock twice, raised libev's wake-up handshake (a
  store plus a full memory fence, there so a producer's `ev_async_send` would write the evpipe
  to end a sleep this pass never takes) — and counted the evpipe as a pollable fd, so the first
  `Park::Loop` of a core, which arms the wake and creates that pipe, put the backend poll QB-187
  had removed back on every later pass for the life of the core. A NOWAIT pass now reads the
  clock once, leaves the handshake down (the sender's flag path delivers, and a byte written
  around a park that lands after its poll is picked up by the next pass through the pending
  flags), and the loop's own pipe is not counted. `qev/bench/bench-pass.c` on i9-12900K: a
  NOWAIT pass over a timers-only loop **51 → 22 ns** on WSL2 g++-14 (over a quiet socket
  132 → 101), 19.7 → 15.8 on MSVC. On qb's path (`ask-cost`): a `co_await qb::ask<E>()` with a
  500 ms timeout **174 → 115 ns** per round trip on g++ (−34 %), 124 → 115 on MSVC, a
  one-chunk timed `ask_stream` 240 → 179 / 327 → 319; the untimed ask, the push and the
  one-core pass unchanged. Tests are qev's (`tests/test-loops.c`: a send or a signal between
  two NOWAIT passes delivered by the very next pass with nothing to poll, 400 cross-thread
  sends into NOWAIT-only and park-interleaved loops each delivered before the next, the evpipe
  not counted after a park).
- **Windows: libev's clocks were the 15.6 ms system tick, non-monotonic — every timer judged
  at that granularity (qev 5.1.0, Huly QB-193).** `ev_win32.c` read `GetSystemTimeAsFileTime`
  (a memory read that steps every 1–15.6 ms; 2.2 measured) as the wall clock and, MSVC having
  no `clock_gettime`, as the monotonic clock too: an `ask` timeout, an `io::async::callback`
  delay, a `sleep`, a retry or the park cap could fire up to 16 ms late, a 0-delay timer armed
  and run inside one tick did not fire, and a wall-clock adjustment moved the loop's now. qev
  reads `QueryPerformanceCounter` (sub-µs, monotonic) and `GetSystemTimePreciseAsFileTime`
  now — the first only since QB-195 (below, with QB-190): libev's misconfiguration block had
  switched the monotonic clock back off on MSVC, and the precise system time stood in for it
  until then. Found by qev's loop suite the first time it ran on MSVC — two checks red on the shipped
  code — green since (39 run / 0 failed / 3 skipped). The cost is stated in the open: a
  precise read is ~16 ns where the tick was 3, so on MSVC the NOWAIT pass is 15.8 → 31 ns, a
  timer arm 5.8 → 24 and the timed ask 115 → 166; the next steps of the qev programme take
  the libev timer off the request path (QB-189) and hand the loop the reading qb already
  makes (QB-190). Linux and macOS are untouched.
- **A core with a timer no longer pays libev a syscall per pass — two defaults libev kept from
  2010, fixed in qev (5.1.0, Huly QB-187).** Any core that owns one active watcher — a request
  timeout, a `sleep`, a retry, a socket — runs `ev_run(EVRUN_NOWAIT)` on every pass, busy or
  idle, and that call cost **297 ns** whatever the loop held (`qev/bench/bench-pass.c`, i9-12900K
  / WSL2 g++-14): libev read its clocks through the raw `clock_gettime` syscall (~95 ns each,
  two per pass, one more per timer arm — a workaround for glibc < 2.17's librt that the config
  probe applied everywhere), and polled the backend even over a loop with no fd. qev now takes
  the syscall only where libc has no `clock_gettime`, counts its active `ev_io` watchers
  (`ev_io_count()`) and skips a poll that would not block when there is no fd. A non-blocking
  pass over a timers-only loop is **50 ns** (−83 %), over a quiet socket 131 (−56 %),
  `ev_now_update` 17.5 (−82 %). On qb's path (`tools/probes/ask-cost.cpp` in qb-vs-others): a
  `co_await qb::ask<E>()` **with a 500 ms timeout** — the documented idiom, which the Savina
  grids never exercised because `bank-transaction` asks with no timeout — went **798 → 172 ns**
  per round trip on g++ and **1108 → 124 ns** on MSVC 19.51 (there the whole cost was wepoll's
  poll per pass), a one-chunk `ask_stream` with a timeout 860 → 238 / 973 → 330. Same-core and
  cross-core cells without a watcher do not move (they never reach the loop). The remaining
  libev cost of a timed request — one clock read and the pass bookkeeping, ~40 ns per pass —
  and the request path without a libev timer at all are the next steps of the qev programme
  (`dev/plans/roadmaps/QEV_PERFORMANCE_ROADMAP.md`, Huly QB-186).
- **An `ask` reply resumes the waiting coroutine on the spot (Huly QB-185).**
  `ask_awaiter::deliver_thunk` — reached from `resolve_ask(e)` in the asker's own handler, on its
  core, in the pass that routed the reply — used to hand the parked frame to the coroutine
  scheduler (`schedule_via_current`: a hash-set insert for the dedup, a ready-queue push, then in
  the next pass's `run()` the pop, the hash-set erase and the resume), while the `task<E>` the
  ask returns already completed by symmetric transfer. The thunk now resumes the frame itself:
  it runs to its next suspension and control comes back into the thunk, and the awaiter it
  lives in may be gone by then (the caller's `co_await` destroys the `task<E>` once it has the
  value), which the code states and honours — nothing of the awaiter or the slot is read after
  the resume. The cancel and timeout paths keep the queue: they run from a token callback or a
  timer, not from the handler. The per-type registration flag is `constinit` (a plain TLS load
  instead of the init wrapper's call on every ask). Measured with the new `ask-cost` probe (one
  core, a coroutine looping `co_await qb::ask<E>()` against a `reply()`ing responder, beside a
  bare push/reply loop), five interleaved launches, i9-12900K: WSL2 g++-14 ask round trip
  **54.0 → 46.7 ns** (−14 %) — the ask machinery over the two passes it cannot avoid 29.7 → 22.4
  (−25 %) — the push round trip 24.4 → 24.3 (untouched); MSVC 19.51 **81.7 → 72.0** (−12 %);
  `savina/bank-transaction`, the one grid cell built on `ask`, WSL2 2c-spin **92.4 → 84.0 ns**
  per transfer (−9 %), 2c-park 93.2 → 88.3, 1c −2 / −3 %; MSVC 2c-park 154.7 → 147.4, 1c
  260.8 → 250.1 (ten-launch censuses). Measured and dropped in the same pass: draining the
  scheduler's ready coroutines right after the receive, in the same pass (for `ask_stream`'s
  `next()`, `ping`, `require`, `ask_all`) — a null result (a one-chunk stream 107 → 105.7 ns)
  that cost ~1 ns on every pass, because a deferred wake already ran in the next pass's io phase
  BEFORE that pass's receive, so its push was handled in that same pass and the queue, not a
  pass, was the price. **What the sanitizer found, and the test it left**: a spawned coroutine
  that completes OUTSIDE `run_ready()` — now the normal shape when its last `ask` is answered —
  parks its frame in the scheduler's deferred-destroy list, and `destroy_all_suspended()`
  scrubbed such a root from that list "so the drain never frees it twice" and then skipped it
  for being `done()`: 192 + 72 bytes leaked per actor whose coroutine finished in the pass it
  died in (`ask-roundtrip` under ASan, 3 tests). The cascade frees a scrubbed root now and
  scrubs its stale ready entry with it, and `listener::has_work()` asks the scheduler for
  `has_work()` — a frame to free is work — so such a frame is freed on the next pass rather than
  at teardown. Tests: `ReplyResumesTheFrameInsideTheRoutingHandler` (the continuation has run
  by the time `resolve_ask()` returns), `LastReplyCompletesTheFrameAndKillsTheActorInTheSamePass`
  (the leak's shape, under leak detection), `HasWorkSeesADeferredFrameAndRunReadyFreesIt`, and
  `DestroyAllSuspendedScrubsOwnedRootFromDeferredDestroy` re-pinned to the new contract.
- **A cross-core hop no longer pays a miss on the producer's own index line: the SPSC ring's
  working indices live on private lines.** `lockfree::spsc::internal::ringbuffer` kept
  `write_index_` — the index the consumer polls — and `cached_read_index_` — the producer's
  snapshot of the consumer's index — on ONE cache line, so every `enqueue` began by loading both
  from the very line the peer had just been polling. On i9-12900K a snoop of that kind leaves
  the owner's copy behind: the load was a cross-core miss on every hop, as costly as the release
  fence behind the publish (a cpu-clock profile of the two-actor `send` round trip put 8 544
  samples on it against 9 633 on the fence). Each side now owns two lines, each in its own
  two-line block so no spatial-prefetch partner belongs to the peer: a PRIVATE line with the
  working index and the snapshot (`write_index_local_` + `cached_read_index_`,
  `read_index_local_` + `cached_write_index_`) and a PUBLISHED line with nothing but the index
  the peer reads; `enqueue`, `dequeue`, `consume_all`, `front`, `write_room` and `empty` touch
  only their side's private copy and *write* the published line to publish — 512 bytes of
  header per ring instead of 128, against 64 KiB of slots, `sizeof` eight lines and `alignof`
  two. Two new qb-vs-others probes found it: `tools/probes/xcore-hop.cpp` (two actors, one per
  pinned core, a `push<>` or `send<>` round trip, and a `jitter_ns` option that breaks the
  PHASE LOCK of a two-actor ping-pong — a 5 ns delay in front of the flush had moved a locked
  round trip by +80 ns) and `tools/probes/raw-ring.cpp` (the same ring shape with no qb in the
  loop: one load of the published index line before the store, and a launch that read ~120 ns
  per round trip never gets below 166). Measured on qb-vs-others in one quiet session per host
  against `develop` `670e9433` (9 + 2, CPUs 0,2; ten-launch censuses on every 2c cell): WSL2 /
  g++-14 ping-pong 2c-park **211.7 → 164.7 ns** per round trip (−22 %), 2c-spin 207.5 → 163.2
  (−21 %), thread-ring 2c **115 → 80 ns** per hop (−31 %, both wait modes), chameneos 2c
  49.1 → 45.6 (−7 %), big 2c −4 %; `dev/bench` `BM_Multi_PingPong_Latency` **253 → 203** (−20 %),
  the 8 × 8 pipeline 322 → 264 (−18 %), `BM_PINGPONG` 64 actors / 8 cores 24.7 → 21.7, the
  cross-core ask −4.5 %; the `xcore-hop` round trip at a random phase send 240 → 198, push
  240 → 159. Windows / MSVC 19.51: ping-pong 2c-park **263.2 → 204.9** (−22 %), 2c-spin
  257.0 → 206.1 (−20 %), thread-ring 2c **138.6 → 98.9** per hop (−29 %), big 2c-park −9 %,
  chameneos 2c −5 %; `dev/bench` `Multi_PingPong` **317.8 → 245.6** (−23 %), the 8 × 8 pipeline
  252.5 → 220.2 (−13 %), the raw-spsc reference 285.6 → 222.9. Nothing else moves, and that was
  measured rather than assumed: every same-core cell (the self pipe is a `segmented_pipe`, not
  this ring), the one-core `pass-cost` probe (12.9 / 17.1 / 25.0 ns → 12.7 / 17.1 / 25.0) and
  the batched cross-core shapes — counting, fork-join, fib, bank-transaction — are level on
  fifteen-launch censuses on both hosts after their grid cells had read +2 to +11 %. The same
  campaign measured and parked the flush-order question (Huly QB-183: no cell beyond its
  spread; five flush positions read 166–237 ns locked with no relation to where the flush sat,
  and the same variant ±10 % from one binary's layout to the next), the "sequence in the slot"
  one-line hop (~3 ns per round trip over two lines on a raw ring — not worth a ring) and
  `movdir64b` (twice as slow: a direct store goes past the caches). Huly QB-184; qb-vs-others
  `docs/TUNING.md` §16.
- **`Actor::time()` samples the clock on demand, once per pass**, keyed on the pass index,
  instead of unconditionally at the top of every pass — **and a pass with no registered callback
  skips the tick phase, so it really is clock-free.** The first form of this entry (`985cbb3a`)
  moved the read rather than removing it: the `qb::LoopEvent` handed to `ICallback::on()` is built
  from `time()`, and it was built on EVERY pass whether or not any actor would receive it, so a core
  with zero registered callbacks — every benchmark, and every server that drives itself from io and
  events — still paid one `clock_gettime` per pass for an event nobody received. `perf` on
  savina/ping-pong at one core (WSL2 / g++-14, `develop` `43f62afe`) put `__vdso_clock_gettime` at
  **39.6 %** of the process. The snapshot copy and the `LoopEvent` now sit behind
  `if (!_callback_list.empty())`. The half that was not obvious: with the wall clock gone, a
  SPINNING core's idle pass shrank to ~20 ns of unserialized code and its cross-core exchange got
  slower for it — ping-pong and thread-ring 2c-spin **+25 %** (ten interleaved launches each, fully
  separated distributions) while every one-core cell took the full gain. The idle poll of the peer
  rings needs ~10–15 ns of serialized work between two reads; an `lfence` alone left +7 / +14 %,
  `spin_loop_pause()` (33 ns on i9-12900K) +9 / +20 %, a bounded tight `has_data()` poll was worse
  than no pacing (+30 %), and the monotonic clock read the park policy already takes on an idle
  pass — `lfence; rdtsc` under the vDSO, 13 ns — put both cells back on the control's figure. So
  the idle clock (`_idle_since`) is now stamped on idle passes in **every** latency mode, a
  latency-0 core included, and only the park itself stays gated on `latency > 0`; a busy pass reads
  no clock in any mode. Measured on WSL2 / g++-14 in one quiet session against `develop`
  `43f62afe` (qb-vs-others, 9 + 2, CPUs 0,2, p50): ping-pong 1c-spin **65.8 → 28.3 ns** per round
  trip (−57 %; shipped 3.1.0 measures 97.9 in the same session), thread-ring 1c-spin **38.1 →
  17.8 ns** per hop (−53 %), 2c-park 219 → 209 / 115 → 108, 2c-spin inside the spread (15-launch
  census: 205.6 vs 209.7 / 104.4 vs 109.3, distributions overlapping), counting level;
  `dev/bench` `BM_Mono_PingPong_Latency` **100.2 → 62.9 ns** (−37 %), pipeline chain 10 actors / 1
  core **65.1 → 31.8 ns** per delivery (−51 %), 8 × 8 cores 314.7 → 314.2, `Multi_PingPong` 257 vs
  258 over eight interleaved runs, ask round trips −3 / −4 %. Windows / MSVC figures in the
  qb-vs-others results (`qb-branch-perf-loop-clock-on-demand/`, both hosts).
- **`spsc::ringbuffer` lays its producer and consumer indices out on separate cache lines and
  each side keeps a private snapshot of the peer's index**, so an uncontended push or pop
  touches one line and re-reads the peer only when its snapshot says full or empty. (Completed
  by the private working lines above: the snapshot and the working index sit on a line the
  peer never reads, and the published index sits alone on the line it polls.)
- **The `qb::ask` and coroutine hot paths allocate nothing per operation that a cancel would
  not need.** `cancellation_token::cancel()` fires its callbacks in place and
  `remove_on_cancel()` neuters an entry rather than erasing it while the walk is live, which
  makes the guarantee every awaiter relied on — *a callback never runs after `remove_on_cancel`
  returned, even mid-cancel* — hold without help; the `std::shared_ptr<bool>` liveness flag
  that `ask_awaiter`, `cancellation_awaiter`, the semaphore park, `discovery_awaiter` and
  `stream_next_awaiter` each carried into their callback (one control block plus a closure over
  `std::function`'s small buffer, per `qb::ask`, per park, per `check_cancelled`) is gone.
  `ask_awaiter` holds its token by reference — `qb::ask()` is its only construction site and
  the by-value context lives in the same frame — and registers its response type once per
  thread per `E` instead of per ask. The per-core ask table is a slot table the correlation
  id itself indexes — `[core:16][generation:26][slot:22]`; take pops a FIFO free list, look-up
  is an index and a generation compare, release is a push, nothing is hashed and nothing
  allocates once the table is warm — rather than an `unordered_map` (a stale id misses on the
  generation, and an id whose core bits are not the resolving actor's is refused before the
  table is even indexed; it went through an open-addressing map first, which `perf` on
  savina/bank-transaction still put at 10–12 % of the core). Take BINDS the slot in the same
  call (`ask_take(owner, slot)`), `finish()` runs once and leaves the destructor a byte to
  compare, and the awaiter takes its entry in its constructor, before the send — so the
  registry is three out-of-line calls per ask rather than five, which is where the cost was
  (`perf annotate`: the residue sat on prologue, epilogue and one `jne`, a `thread_local`
  guard per access on g++, no miss anywhere). Measured on savina/bank-transaction
  (`qb-vs-others`, same quiet session, control → candidate / candidate again, 9 + 2): the
  registry 12.8 → 4.36 % of the core, 1c-spin p50 7.70 → 7.21 / 7.25 ms and 1c-park
  7.58 → 7.30 / 7.24 on WSL2/g++-14 (≈ 9–10 ns per ask, 154 → 144 ns per transfer), 2c and
  the `dev/bench` round trips inside their spread; on Windows/MSVC every cell is inside its
  spread (MSVC has no per-access TLS guard to skip), and
  the coroutine scheduler's three `std::unordered_set<void*>` (`in_flight_`, `owned_frames_`,
  `suspended_coroutines_`) and its `std::deque` ready queue are a `flat_ptr_set` and a
  power-of-two `ready_ring` — MSVC's deque block is one 16-byte item, so every push was a
  `malloc`. Measured quiet-host, alternating A/B, medians of five: ask round-trip
  879–919 → 734–743 ns same-core on Windows/MSVC (WSL2/g++-14 990 → 902), `ask_all` over 8
  responders 7.44 → 4.18 µs (WSL2 4.86 → 3.42), `spawn` latency at 1000 in flight 270 → 185 µs
  (WSL2 378 → 152), 512 parked coroutines released through a semaphore / mutex / rwlock / latch
  2.7–3.7× faster on both platforms, `parallel_map` 1024/32 541 → 366 µs (WSL2 215 → 121),
  `shared_task` fan-out 512 143 → 53 µs (WSL2 49.2 → 20.4). Nothing on the per-item
  `async_stream` path changed and its cells move ±3–9 % in both directions across the two
  compilers.
- **Two coroutine benchmark harness defects fixed, so those cells now measure the work.** Six
  actor harnesses summed a mean-RTT counter with `kAvgIterations` semantics they never asked
  for (`record_mean_rtt_counter` in `shared/BenchmarkIterationSink.h` is the one accumulator
  now), and the four qb-io coroutine harnesses' `drain_until` pumped with `run_for(1ms)`, which
  slept a millisecond per trip (~5 ms at Windows' timer granularity) *including* the trip that
  had just satisfied the predicate — every cell reported 5–6 ms wall and 0 CPU time. The pump is
  `run(EVRUN_NOWAIT)` now; `Semaphore/512` reads 36.7 µs on Windows where it read 127.
- **`reply()` / `forward()` no longer stall the copy on their own header stores.** Written as
  `std::swap(dest, source)` + `alive = 1` + `send`, the relocation's first wide load spanned two
  4-byte stores still in flight — measured on savina/bank-transaction, libc `memmove` was 4.3 % of
  the core, all of it that load. Both now go through `detail::event_wire`: one 16-byte header
  store, the copy, and only THEN the original's `alive` raised (see Fixed for why the order is
  the contract). p50 on the shape moved **8.25 / 8.08 / 5.06 / 4.93 ms** (1c spin, 1c park, 2c
  spin, 2c park) to **8.19 / 8.22 / 4.54 / 4.60 ms** on Linux/g++-14. The whole chain, base
  `9d4aa94c` → this commit, measured in ONE quiet session per host beside shipped 3.1.0
  (qb-vs-others `docs/TUNING.md` §12): WSL2 g++-14 **9.40 / 9.44 / 5.09 / 5.02 → 8.06 / 8.80 /
  4.56 / 4.77 ms** (3.1.0: 14.71 / 14.58 / 9.21 / 9.31), Windows MSVC **13.65 / 13.86 / 7.97 /
  7.78 → 12.91 / 12.82 / 7.57 / 7.56** (3.1.0: 25.48 / 25.45 / 29.20 / 33.45) — −14 % / −10 %
  at 1c / 2c spin on g++, −5 % / −5 % on MSVC, and 1.8× / 2.0× (WSL2), 2.0× / 3.9× (Windows)
  over shipped 3.1.0.
- **The receive path writes nothing into an event before routing it.** `__receive__` and the
  flush stored `alive = 0` into every arriving event; that byte store into a line the dispatch
  then loads whole was 70 % of `deliver_thunk`'s first-header-load time on the same shape. An
  event handed to any transport now carries `alive == 0` structurally — `event_wire`'s helpers
  clear it in the header store, its `copy` clears it in the copy — so the store said nothing.
- **An actor's coroutine census is an intrusive, single-threaded refcount, not a
  `shared_ptr<atomic>`.** The lazily-allocated counter above is `detail::coro_census` now
  (`{active, refs}`, `qb/core/Actor.h`) behind `detail::coro_census_ref`, which the spawn wrapper
  copies and releases: every `spawn` was a `shared_ptr` copy — two atomic RMWs — plus an atomic
  `fetch_add`/`fetch_sub` on the count, on a counter only ever touched from the owning core's
  thread. Same guarantee (the count outlives the actor, the last frame frees it), zero atomics.
  `cancellation_token`'s state took the same shape: an intrusive non-atomic `refs` in place of
  `shared_ptr`, with explicit copy/move (`CancellationToken.RefcountFollowsCopiesAndMoves`,
  `CancelSurvivesCallbackDroppingLastOtherHandle`).

### Added

- **An event type wider than the cross-core mailbox ring is refused at compile time (Huly
  QB-61).** `qb::detail::event_fits_ring<T>` -- the `sizeof`-derived bucket count against
  `qb::detail::max_deliverable_buckets`, the ring's slot count (1023 buckets, ~64 KiB with the
  default 64-byte bucket) -- is asserted in `routing_safe_type_id<T>()`, the funnel every enqueue
  sink reaches, with a message naming the remedy (bulk data behind a pointer member,
  `Pipe::allocated_push`). Such an event could never be delivered cross-core: the flush disposed
  it and logged a CRIT, and the message was lost. The runtime drop stays for the trailing bytes
  of an `allocated_push`, a runtime quantity. `SharedCoreCommunication::MaxRingEvents` and
  `VirtualCore::kMaxDeliverableBuckets` are that one constant, asserted equal. Both polarities
  are pinned in `event-field-shadow` (a payload rounding to exactly the ceiling accepted, one
  byte past it and a 1 MiB blob refused -- sized by the ceiling, never by `sizeof(qb::Event)`,
  because the Itanium ABI reuses the base's tail padding where MSVC does not), and the
  event-shadow negative-control battery plants the 1 MiB event at all five entry points.
- **Abandoned coroutine frames are reported in every build, and counted (Huly QB-84).**
  `~CoroutineScheduler` deliberately abandons frames still suspended on a watcher or a wait list
  rather than destroy them (their watchers still reference them); until now the only trace was an
  `fprintf` behind `#ifndef NDEBUG`. `qb::io::async::report_abandoned_coroutine_frames` -- out of
  line in `qb/io/logger.cpp`, the placement and policy of the detached-exception report --
  prints one WARNING line on `qb::io::cerr` and adds to
  `qb::io::async::abandoned_coroutine_frames_total()`, the process-wide tally an operator or a
  test reads back once the frames are gone. The lifecycle the framework drives itself
  (`~listener`, `reset_coro_scheduler()`) runs `destroy_all_suspended()` first and so DESTROYS
  parked frames rather than abandon them -- pinned in `scheduler-abandoned-frames` beside the
  directly-owned scheduler the report is for.
- **clang-cl is a supported Windows toolchain: the `clang-cl` preset, 0 warnings, the suite
  green (Huly QB-201).** LLVM's Clang behind MSVC's command line, ABI, CRT and STL, and on the
  same host, tree and CRT it ran qb's dispatch **10–18 % faster than MSVC 19.51** (savina/ping-pong
  1c 31.6 → 27.4 ns, big −13.6 %, fib −10 %, `pass-cost` k = 1 −9.8 %, `push` −9 %; qb-vs-others
  `results/desktop-b67osn6-win-msvc/qb-46-clang-cl/`, QB-46 — half of the MSVC/g++ gap is codegen,
  the other half the platform). `qbCompiler.cmake` recognises it (`CMAKE_CXX_COMPILER_ID` Clang
  with `CMAKE_CXX_COMPILER_FRONTEND_VARIANT` MSVC) and gives it the MSVC flag set with clang's
  exemptions: through the GCC/Clang branch it took `-Wall`, which clang-cl reads as `/Wall` =
  `-Weverything` (17 919 warnings on this tree), plus `-fPIC` / `-fomit-frame-pointer` /
  `-ffunction-sections` ignored with a warning each; the event loop's strict GNU warning set is
  left out for the same reason (1 233 more on `ev.c`), its CRT deprecations of `dup2` / `close` /
  `getenv` declined on the target; googletest's four targets carry the `-Wcharacter-conversion`
  exemption (gmock did not even compile: its own CMake adds `-WX` under clang-cl). `cmake --preset
  clang-cl` on Windows; `readme/7_reference/building.md` has the row.
- **`qb::allocator::segmented_pipe<T>` + `segment_pool<T>`** (`qb/system/allocator/segmented_pipe.h`)
  — a FIFO of fixed-size segments (256 KB, from a pool the owning `VirtualCore` keeps) that grows
  by linking a segment behind the tail and never moves what it holds: `allocate_back(n)` is a
  compare and a cursor add while the tail has room, a range never straddles two segments, a
  request wider than a segment gets a dedicated exactly-sized one, and the read side walks
  `front()` / `consume_front()` / `pop_front()` a segment at a time, each popped segment going
  straight back to the pool. `qb::VirtualPipe` is now this type (was `allocator::pipe<EventBucket>`).
- **`qb::allocator::slab_cache`** (`qb/system/allocator/slab.h`, `qb/io/slab.cpp`) — the
  process-wide source of the pool's memory: 2 MB slabs mapped by the platform (`mmap` trimmed to
  a 2 MB boundary on POSIX, `VirtualAlloc` on Windows), on Linux `madvise(MADV_HUGEPAGE)`d and
  populated in one `MADV_POPULATE_WRITE` pass (5.14+), carved eight standard segments to a slab,
  and kept on a free list when a pool gives them back so the next engine or core draws memory
  that is already mapped and faulted. `trim()` returns the cached slabs to the OS. Cold path
  only — one acquire per eight segments of growth, never per event.
- **`CoreInitializer::setIdleSpin()` / `Main::setIdleSpin()`** — how long an idle `latency > 0`
  core keeps polling before it parks on its mailbox, a time floor measured from its first idle
  pass (default `kDefaultIdleSpin`, 50 µs; `getIdleSpin()` reads it back). Until now the floor
  was an event-count credit refilled from the previous pass, which parked a one-event-per-pass
  workload after two or three empty passes: every hop of a two-core request/response exchange
  paid an OS park + wake (measured 2–13 µs against ~300 ns of polling). `setIdleSpin(0)` restores
  the park-on-first-idle-pass behaviour.
- **`listener::has_work()`** — whether a qb-io `run()` turn has anything to do, read from the
  loop's own `ev_active_count()` / `ev_pending_count()` plus the deferred queue and the coroutine
  scheduler's ready list. `VirtualCore` uses it to gate its libev pass; consumers driving a
  listener with `EVRUN_NOWAIT` get the same gate.
- **`mpsc::ringbuffer::has_data()`** — does any producer ring hold an item; the predicate of the
  mailbox park.
- **`listener::run_once_for(cap)`, `arm_wake()` / `disarm_wake()` / `is_wake_armed()`, `wake()`**
  — the park half of a qb-io loop: one `ev_run(EVRUN_ONCE)` turn that blocks in the backend poll
  for at most `cap` (a one-shot timer keeps the loop alive and bounds the block) until a watcher
  fires or `wake()` — `ev_async_send`, the one libev call safe against a concurrent `ev_run` —
  lands from another thread. A turn that already has a deferred callback, a ready coroutine or a
  pending event does not block, because `ev_run` computes its wait from watcher deadlines alone.
  The embedded qev profile keeps the `async` family for it (`QB_EV_ASYNC_ENABLE 1`; six families
  compiled out instead of seven — three symbols and 24 bytes of `struct ev_loop`, measured).
- **Emplace forms of `qb::ask` and `qb::ask_by`** (`qb/core/patterns/request.h`):
  `co_await qb::ask<Deposit>(ctx, account, 500ms, amount, txn)` constructs the request **in its
  pipe slot** and writes each field exactly once, where the by-value form built a temporary,
  moved it into the pipe (a `memcpy` whose first 16-byte load sits on header fields the
  constructor had just written with narrow stores — a store-forwarding stall on every ask), and
  then set the correlation id on the copy. `CoroContext::push` / `push_to` now return the built
  `E&` so the id can be set in place. `ask_by<E>(ctx, target, dl, args...)` is the deadline twin
  and fails fast on a spent budget without building anything. Measured on savina/bank-transaction
  (one ask per transfer, Linux/g++-14): `Account::start`'s frame — 21.7 % of the core, the
  by-value build and its copy — left the top of the profile, and the shape's p50 moved from
  **9.74 / 9.60 ms** (1c spin/park, `develop` `9d4aa94c` — the base this work branched from,
  NOT shipped 3.1.0, which measures 14.71 / 14.58 in the same session; the label was corrected
  after the control was re-measured beside it) to **8.25 / 8.08 ms** before the wire work
  below. Tests: `ActorCoroutineAsk.EmplaceAsk*` (6).
- **`cancellation_token::cancel_hook` + `token.link(hook)`** (`qb/io/async/coroutine/cancellation.h`):
  an intrusive, allocation-free cancellation registration — a `{fire, ctx, prev, next}` node the
  caller owns, linked into the token's state and unlinked on completion, fired (after being
  detached) before any `on_cancel` callback. `ask_awaiter` uses it in place of `on_cancel`, whose
  `std::function` + vector push was one heap allocation per ask and a linear `remove_on_cancel`
  per completion. `link()` on an already-cancelled token fires inline and returns `false`; a hook
  may unlink a sibling from inside its own `fire`. Tests: `CancellationToken.Hook*`,
  `CancellationToken.LinkOn*` (9 new).
- **`qb::detail::event_wire`** (`qb/core/Event.h`): the event header as one 16-byte unit —
  `swap_dest_source(e)`, `set_dest(e, dest)` and `copy(dst, src, bytes)`, each composing the
  header in one register (SSE2, NEON, or two 64-bit words) and storing it **once**, with the
  liveness bit settled in the same store; `copy` reads the header back as exactly the bytes that
  store wrote, then moves the tail. Layout assumptions are `static_assert`ed against `qb::Event`
  itself. Tests: `EventWire.*` (12).

### Fixed

- **The embedded loop's shared object carries the qev version** (`src/qb/ev/CMakeLists.txt`,
  byte-shared with isndev/qev): a `BUILD_SHARED_LIBS=ON` build derived the library `VERSION` as
  libtool's current.age.revision with age and revision pinned to 0, naming every release of a
  major line `libqev.so.5.0.0`; it is `PROJECT_VERSION` now, SONAME `libqev.so.5`.
- **`qb::ask_guarded` crashed under clang 15–21 at `-O2`/`-O3` on x86-64 Linux and Intel macOS, and
  every pattern that takes its request by value was one frame layout away from the same fault (Huly
  QB-213).** LLVM folds a coroutine parameter copy the body never writes back into the caller's
  `byval` argument slot, then spills that slot into the coroutine frame at the natural alignment of
  the LLVM struct type (8) while every read keeps the C++ alignment (64 for a `qb::Event`): the first
  aligned 16-byte load out of the slot faults whenever its frame offset is not a multiple of 16 -- a
  crash that appears or vanishes with the layout, at `-O2` and above only, invisible to `-O0`, ASan and
  UBSan (LLVM issue 159571, fixed by pull request 159765 in LLVM 22 and backported to no earlier
  branch; GCC and MSVC build parameter copies as frame members, and under clang-cl the Windows ABI
  passes such arguments by reference). The new `qb::io::async::pin_frame_copy(param)` makes the copy a
  written, escaped object with a memory-operand asm barrier -- the asm emits no instruction, the copy
  costs what the spill cost plus, where a pattern hands the request to an inner coroutine, one 64-byte
  stack copy the optimiser used to forward (`ask_guarded<Ping>.resume`: four such copies instead of
  three), and the call is a no-op everywhere but clang on a `byval` ABI -- so the optimiser keeps it
  and the frame lays it out at its declared alignment; the nine request-taking pattern coroutines (`ask_by`, `ask_retry`, `ask_guarded`,
  both `ask_all`, `gated_ask`, `ask_any`, `ask_quorum`, `ask_stream`) call it on their request -- `ask`
  itself stopped being a coroutine in this release (Changed, QB-214) -- and
  the coroutine chapter tells a user coroutine when to do the same. Reproduced on WSL2 Debian 13 with
  clang 19.1.7: `coroutine-resilience` and `init-patterns` SIGSEGV at `-O3` on a 64-byte copy from
  frame offset 360; an IR census of the resilience test found exactly that one frame copy whose
  claimed alignment its offset cannot satisfy, none after the pin, and the 202-test standalone suite
  green at `-O3`. qb's Linux CI gains a clang-19 lane so the oldest clang still common on developer
  machines keeps that shield honest.
- **clang-cl: every `task<E>` over a `qb::Event` crashed on its first `co_await` — the MSVC STL's
  `coroutine_handle::from_promise()` / `promise()` are wrong for an over-aligned promise, and qb
  now goes around them (Huly QB-200).** The STL implements both as
  `__builtin_coro_promise(ptr, 0, ...)`, an alignment of zero that MSVC's own compiler ignores (it
  lays every promise out at offset 16 of the frame, whatever its `alignas`) and that clang, which
  lays an `alignas(64)` promise out at offset 64, turns into a handle 48 bytes into the frame:
  `resume()` calls whatever bytes sit there. Every `qb::Event` is cache-line aligned, so every
  `task<E>` over an event — `qb::ask`'s result, every request/reply coroutine — has an
  over-aligned promise, and under clang-cl 22 every `ask` test died with `0xC0000005` at `-O0` as
  at `-O2` while `coroutine-basics` (a `task<int>`) passed. Found by the QB-46 compiler A/B and
  reproduced in thirty lines with a bare `alignas(64)` promise (delta 16 wrong, 64 right).
  `qb/io/async/coroutine/promise_access.h` carries `detail::handle_from_promise` /
  `detail::promise_of`, which hand the builtin `alignof(P)` on clang-cl and ARE the standard calls
  everywhere else; the four `from_promise` and twenty-eight `promise()` of `task.h`,
  `generator.h`, `scheduler.h` and `VirtualCore.cpp` go through them. Test
  `qb-io-test-unit-over-aligned-promise` asserts the promise's alignment ≥ 64 first, then the
  handle→promise round trip and a `task<Wide>` awaited sixteen times; under clang-cl the whole
  suite is green (194/194).
- **`QB_EV_BACKEND=iouring` ran a quiet socket's pass 47× slower than `epoll`; it is at parity
  now, and every Linux CI job of qb runs the suite on both (qev 5.1.0, Huly QB-81).** The env
  variable had shipped since 3.1 with no figure behind it, and the first measurement (the
  `io-pass` probe, one pinned core, a loopback pair) read **1345 ns against 28.5** for the pass a
  core pays over one quiet fd — a syscall storm inside the backend (the deadline timerfd armed at
  "now" on every non-blocking poll, expiring at once, drained and re-armed through
  `io_uring_enter`, three syscalls a cycle at 300k cycles a second), then a ready fd noticed only
  at the scheduler tick once the storm stopped (`COOP_TASKRUN` defers completion work to the
  next syscall, and a quiet loop made none), then a timers-only loop that never counted as
  timers-only (the backend's own timerfd watcher in `iocnt`, so QB-187's no-poll pass and
  QB-190's inline gate never applied). All three are in qev's changelog; on this side the
  backend is EXERCISED: `tests/io/system/CMakeLists.txt`'s `-DQB_IO_EV_TEST_BACKENDS` matrix gains
  an anti-vacuity guard (`event-loop-lifecycle` joins the backend-sensitive set with a case that
  reads the ambient `QB_EV_BACKEND` — pinned, the backend must be compiled in and a fresh
  listener must be ON it, else a variant would test `epoll` under an io_uring name; a seccomp
  profile refusing io_uring is the realistic case), `.github/workflows/cmake.yml` enables
  `epoll;iouring` on every Linux job, and the whole suite was forced onto io_uring under
  `sanitize` and `sanitize-thread`: 385/385 each, 0 fallback. Measured against `epoll` on WSL2
  (kernel 6.6, g++-14, medians): a pass with one quiet socket at the default 1 µs cadence
  28.8 / **26.4** ns, polled on every pass 126.9 / **40.9**, one far timer 26.5 / 26.4, wake p50
  3.98 / 4.18 µs, a parked core woken by a socket p50 41.6 / 41.3 µs, syscalls on a quiet socket
  960k/s against **1/s**. Parity with a different shape — no syscall on a quiet pass, ~0.2 µs more
  per delivered event, two syscalls per park — so **`epoll` stays the default**; io_uring is the
  right choice for a core that polls on every pass. The table and the reasoning are in
  `readme/6_guides/performance_tuning.md` ("io_uring, measured (3.2.0)").
- **`CoroutineScheduler::current()`'s fallback and two awaiter defaults created libev's global
  default loop from a core thread — a data race, and a loop nobody pumps (Huly QB-197).**
  `CoroutineScheduler` stored an `ev::loop_ref` it never read, and the one effect of its default
  argument `ev::get_default_loop()` was to CREATE the process-wide default loop from whichever
  core thread first took the `current()` fallback — an actor's `onInit` awaiting during the
  first resume of `__drive_init__`, before `__begin_activation__` had set the listener's
  scheduler as current — so ThreadSanitizer, running the whole suite on io_uring, reported the
  read of `ev_default_loop_ptr` in another core's `ev_loop_destroy` racing that creation. The
  member and the parameter are gone: the listener constructs its scheduler bare, the fallback
  creates nothing global. `timer_awaiter` and `socket_awaiter` lose the same default argument —
  the header already warned that the default loop parked the coroutine for ever, the API doc
  lists the loop as a parameter, and every construction site injects `listener::current.loop()`.
- **The sanitizer and coverage presets instrument the event loop at last, and its wake protocol
  is ThreadSanitizer-clean (qev 5.1.0, Huly QB-192).** The embedded `qev` target never went through
  `qb_apply_compiler_flags()`: 548 TUs carried `-fsanitize=thread` and `ev.c` did not, so every
  `sanitize` / `sanitize-thread` / `coverage` run of qb had measured an uninstrumented loop
  (0 `__tsan` hooks in `ev.c.o`; 19 `__tsan` / 25 `__asan` hooks and 389 gcov counters now). Once
  it was, TSan found the loop's cross-thread wake flags exchanged through `volatile` accesses
  fenced by hand — correct on every target and a race by the letter of C11 — fixed in qev with the
  `__atomic` builtins at zero cost (codegen-identical, proven), and `listener::_wake_is_pending()`
  reads that flag with acquire semantics on this side. The instrumentation had fallout of its
  own, each a real defect: clang's function sanitizer rejected libev's callback dispatch
  (exempted on the two dispatch functions), gcov counters bumped from every core thread made lcov
  refuse the report (`-fprofile-update=atomic`), and a `(void) ::read()` in the shared fd fixture
  that Ubuntu's fortified glibc refuses to let a cast silence. Three presets 375/375 with `ev.c`
  inside, a hundred consecutive NOWAIT stress runs under TSan clean.
- **A build whose OpenSSL or zlib was not found no longer compiles as if it had been.**
  `qb_initialize_project_configuration()` emitted `QB_WITH_SSL=1` / `QB_WITH_COMPRESSION=1` from the
  raw options BEFORE `qbDependencies.cmake` looked for the libraries, and a miss there only flipped
  the option OFF for the summary — so a host without OpenSSL that left the default ON compiled
  every TU, and exported to every consumer of the installed package, with `QB_WITH_SSL=1` while
  the configure printed `SSL: OFF` (measured on Windows/MSVC with neither library discoverable:
  177 compile lines carrying both definitions, 0 carrying `QB_HAS_SSL=1`). qb's own sources gate on
  `QB_HAS_*` and were right; anything reading the documented `QB_WITH_*` name was lied to — qbm-http's
  `body-uncompress-malformed` test `#include <zlib.h>`s under it, which is a compile error in exactly
  that degraded build. The two definitions are now emitted next to the `QB_HAS_*` ones, after
  detection, from the value the summary prints (0 of either in the same configure); that test
  reads `QB_HAS_COMPRESSION` like the rest of the tree.

- **The dense dispatch table no longer reallocates on every new actor id.** `router::key_table`
  grew with `reserve(max(idx + 1, size() * 2))` on each insert — one element past what the previous
  doubling had left — so every subscription of a NEW id copied the whole table: O(n) per
  `registerEvent`, O(n²) per core, times one table per event type. Invisible to every static-topology
  test and benchmark (the tables reach their size once and stay there) and catastrophic to a dynamic
  one: savina/fib (57 313 actors born and dead inside one window, seven subscriptions each) measured
  **43.2 s** on Windows/MSVC and the equivalent on Linux against CAF's 86 ms, super-linear in the live
  count. The table now grows by CAPACITY (`reserve` only when `idx >= capacity()`, doubling it) —
  178 ms on the same run, linear again. Introduced on `develop` with the dense tables (axis I); never
  shipped.

- **The first non-blocking TLS connect of a process no longer reads as a failure on Windows.**
  `ssl::socket::n_connect(endpoint, hostname)` returned the TCP connect's -1 ("in progress") and
  then minted the SSL state; the process's first `SSL_CTX_new()` runs OpenSSL's one-time library
  init, whose successful Win32 calls clear the thread's last-error slot — measured with a probe,
  that call and only that one turned a pending `WSAEWOULDBLOCK` into 0. Every caller reads
  `get_last_errno()` after the return to tell "in progress" from "failed":
  `async::tcp::connector::run()` saw 0, `socket_no_error(0)` is false, and the first TLS client
  connect of a process was delivered as a failure — on POSIX `errno` is untouched by the same
  calls, so nothing else could see it. `n_connect` now captures the connect's errno before the SSL
  setup and restores it before returning. Surfaced by `verify-windows.ps1` on the 3.2 candidate:
  `ssl-socket-loopback`'s `NonBlockingConnectVariantsPrepareSslState` failed with
  `n_connect result=-1 errno=0` exactly when `--gtest_shuffle` drew it first (1 of 5 presets that
  run; 5/5 in isolation, 0/N after any prior TLS connect). `ssl-first-connect-errno` pins it: one
  test alone in its binary, so it is the process's first SSL operation on every platform whatever
  the shuffle seed.
- **A sanitized build no longer links a system GoogleTest.** Under `QB_SANITIZE` the
  `FIND_PACKAGE_ARGS` system-first lookup is not offered for GoogleTest (nor Google Benchmark):
  the pinned tag is built with the same sanitizer flags as every other target. A system package
  is compiled without the sanitizer, and libc++'s container annotations then disagree between
  its TUs and ours — `GTestIsInitialized()` copies the argv vector `GetArgvs()` built inside the
  library, and AddressSanitizer reports a `container-overflow` that is not one. Measured on
  macOS 26.6 / AppleClang 21 with Homebrew googletest: 3 of 372 root `sanitize` tests aborted,
  intermittently (heap layout decides), and the same binaries pass with
  `detect_container_overflow=0`. `QB_USE_SYSTEM_GTEST=ON` still forces the system package and
  now warns under a sanitizer.
- **The start barrier yields once it has spun.** `Main::__wait__all__cores__ready()` and the
  calling thread's wait in `Main::start(true)` spun on the ready counter without ever yielding,
  so an engine started with more cores than CPUs — `hardware_concurrency()` ignores affinity
  masks and cgroup quotas — made the last core to initialise compete for a CPU against every
  core already waiting for it. Under ThreadSanitizer that is a hang, not a delay: on a 24-vCPU
  WSL2, 23 spinning acquire loads held TSan's atomics lock in read mode continuously, the 24th
  core's `fetch_add` never got in, and `MainLifecycle.StopMultiCoreGracefulNoError` ran past its
  600 s timeout at any CPU count. Both loops spin 1024 times and then `yield()`; the same test
  completes in 2 s and the signal variant went from 61 s to 2 s. **And then it sleeps**: with
  one CPU per waiter there is nobody to yield to, `yield()` returns at once, and the polls'
  acquire loads still starved the last core's every atomic op behind 23 readers of TSan's
  atomics lock — the three multi-core lifecycle tests measured anywhere from 0.1 s to 30 s per
  run on the same host. After 256 yields the poll sleeps 50 µs between loads (one shared
  `wait_sync_start` for both loops); the tests take 100 ms, every run, and an engine whose
  cores arrive more than ~100 µs apart pays at most one quantum, once.

- **A cross-core `forward()` of an event already `reply()`ed delivered a copy the receiver never
  destroyed.** `send(Event const&)`'s cross-core fast path relocates the ORIGINAL bytes into the
  peer's mailbox, and after a `reply()` those bytes carried `alive = 1`; the receive-side
  `alive = 0` store masked it — until that store was removed (above), when the dispatcher skipped
  the destructor on every such copy and the payload leaked. `send` now refuses to relocate a
  raised flag: an already-replied event takes the local pipe, whose `event_wire::copy` clears it,
  and `reply()`/`forward()` raise the original only AFTER the copy is taken. Reply-then-forward
  in one handler yields two owning copies, each destroyed exactly once, same core or not —
  `RelayChain.*` (5), including both `*ReplyThenForwardFanOutDestroysBothCopies` polarities.
- **The `timer_awaiter` and `socket_awaiter` usage examples compile again.** Their `@code`
  blocks in `qb/io/async/coroutine/awaiter.h` still built the awaiter without the event loop
  QB-197 made a required constructor argument, so the two examples the doc-example guard had
  gated stopped compiling (`no matching constructor`, measured by its compiling half on
  macOS/AppleClang 21 — the half `--check-baseline` cannot run). They pass
  `qb::io::async::listener::current.loop()` now, exactly what `sleep()` / `wait_readable()` /
  `wait_for_io()` inject, and each names the helper that spells it for you.

## [3.1.0] - 2026-08-30

### Added

- **Windows console control events now reach the signal pipeline.** A supervisor stopping a
  qb process from outside — the runner sending CTRL_BREAK to a process group, a console
  window closing — previously killed it with no actor teardown: SIGTERM is never
  OS-delivered on Windows, and nothing mapped the console events the OS does deliver.
  `install_default_signals()` now installs the console-control bridge: the CRT raises
  CTRL_BREAK and CTRL_CLOSE as `SIGBREAK`, and the bridge re-raises it as the `SIGTERM`
  the rest of the pipeline — and every actor's default kill path — already speaks. Written
  cross-platform actor code (`on(SignalEvent)` with `SIGTERM`) needs no `#ifdef`. An
  explicit `registerSignal(SIGBREAK)` still delivers `SIGBREAK` untranslated. CTRL_CLOSE
  grants ~5 s before the OS kills the process; the engine teardown fits well inside.

## [3.0.1] - 2026-08-29

### Changed

- **Lockstep patch with the qb 3.0.1 train**, cut for qb-examples (a failed bind reported success
  in three programs, Huly QB-4). In this repository: the byte-shared `src/qb/ev/CMakeLists.txt`
  registers the loop's own tests the way qev does; `scripts/gen-llms-txt.py` strips HTML comments
  by scanning rather than by regex; `scripts/ci-install-linux-dependencies.sh` installs
  `software-properties-common` only where the archive has it; two auction-house citations re-keyed.

## [3.0.0] - 2026-08-20

**This is a major release, and it breaks source in eight places.** Count them here rather than
discovering them one build error at a time — *Removed* carries five and *Changed* three:

| | What breaks | Section |
|---|---|---|
| 1 | The vendored `nlohmann/json.hpp` is gone; nlohmann is now a **real dependency you must have** | Removed |
| 2 | The four `.tpp` headers — including `<qb/core/Actor.tpp>`, `<qb/core/Pipe.tpp>`, `<qb/core/Main.tpp>` | Removed |
| 3 | `<cube.h>`, the whole-framework umbrella, left the installed public surface | Removed |
| 4 | `SO_NOSIGPIPE` is no longer defined by qb | Removed |
| 5 | `std::to_string(const uuids::uuid &)` | Removed |
| 6 | The unprefixed socket-portability macros are **off by default** | Changed |
| 7 | `qb::Event::id_type` is now `qb::EventId` (a `uint16_t`) in *every* build mode | Changed |
| 8 | `qb::type_id<T>()` / `Event::type_to_id<T>()` / `detail::type_id_for<T>()` now require a **complete** `T` | Changed |

Each row is a bullet below, with the migration. [VERSIONING.md](./VERSIONING.md) reserves removals
that require source edits for a major release.
The vendored event loop's rename (`ev_*` → `ev_*`, `<qb/vendor/ev/ev++.h>` →
`<qb/vendor/qev/ev++.h>`) has now landed, and so has the qbm public include prefix — as
`<qbm/http/...>`, `<qbm/pgsql/...>`, `<qbm/redis/...>`, not the `<qb/...>` spelling this note
previously anticipated. Keeping `qbm/` leaves the installed location `include/qbm/<name>/`
untouched, so every CI assertion holds through the migration, and it keeps the two package
roots disjoint: `include/qb/` stays qb's alone rather than becoming co-owned by four
independently-versioned packages. The last structural break has now landed too: the four
installed `.tpp` headers are gone (see *Removed*), which requires a major bump on its own.

The qbm modules version in lockstep with the framework: `qbm-http`, `qbm-pgsql` and `qbm-redis` all
carry `3.0.0`. They are not standalone-configurable (they call `qb_register_module` / `qb_add_test`,
which an installed qb does not ship), so their version only ever means "the framework this was built
against" — and the include-prefix move above lands hardest in exactly those modules.

### Added

- **A CI job for the three packaging mechanisms this release added, which shipped with none.**
  `install-consume.yml`'s `packaging-switches` covers `QB_REQUIRE_FEATURES` (a degraded feature must
  become a configure error, with the default-warn path as its control so the check cannot go
  vacuous on a runner where the feature happens to be satisfiable), `QB_USE_SYSTEM_NLOHMANN`
  (`OFF` selects the bundled copy; an out-of-range value is rejected), and
  `share/qb/abi-fingerprint.txt` (the installed `qb-abi` line must be byte-identical to the string
  inside the archive it describes — that non-drift is the file's whole contract — and every
  configuration field must carry a value).
- **`qb::detail::prepare_event_storage`** (`core/Event.h`) — debug-only preparation of an event's
  bucket range before its payload is constructed into it. See *Fixed*: it is what makes
  `SharedCoreCommunication::send`'s self-pointer guard sound rather than merely suggestive.
- **`QB_USE_SYSTEM_NLOHMANN` — a tri-state (`AUTO` / `ON` / `OFF`) for the nlohmann/json source,
  and the first of the three things a distribution packager was missing.** `AUTO` (the default)
  probes for a system `nlohmann_json` and otherwise fetches the pinned `QB_NLOHMANN_GIT_TAG`
  (`v3.12.0`) via `FetchContent`, subject to `QB_DEPS_FETCH_FALLBACK` — the same system-first /
  git-fallback policy zlib, GoogleTest and Google Benchmark already follow. `ON` *requires* a
  system copy and hard-fails at configure time if it is absent; `OFF` always fetches. See
  *Removed* for why the bundled copy this option originally selected no longer exists.
- **`QB_REQUIRE_FEATURES` — make a silent feature downgrade a configure-time error.** Default `OFF`
  keeps the developer-friendly behaviour (warn, set `QB_HAS_<x>=FALSE`, carry on). `ON` turns every
  such downgrade into `FATAL_ERROR`. This exists because a hermetic packaging environment (vcpkg, a
  buildd chroot, a brew sandbox with no network) that cannot see OpenSSL or zlib produced a
  **quietly reduced** package at exit 0, and the packager's only way to notice was to inspect the
  artefact afterwards. Reached through the new `qb_feature_degraded()` helper, which is only called
  on a genuine degradation — an `AUTO`/`OFF` resolution is not one and does not go through it.
- **`share/qb/abi-fingerprint.txt` — a prebuilt prefix now records what it was built with.** Until
  now the only answer to "what is in this bottle?" was
  `strings lib/libqb-io.a | grep '^qb-abi '`, which needs the archive, the right grep, and prior
  knowledge that the string exists — and it covers only the five link-enforced ABI axes, not the
  feature flags that silently downgrade at configure time. The `qb-abi` line is **read back out of
  the built archive**, not re-derived from CMake variables, so it cannot drift from the artefact
  the way every other hand-maintained version string in this tree already has; if the archive does
  not contain it, the file says so and the install warns, rather than emitting a plausible-looking
  line. Documented in [INSTALL.md](./INSTALL.md).

- **`scripts/check-header-extensions.py` and `scripts/check-header-linkage.py` — the two header
  rules 3.0 relies on, made enforceable instead of remembered.** Both run in the `format-check` CI
  job (pure Python, no toolchain) and in the superproject's `dev/agent/verify.sh`.
  - The first fails if a `.tpp` or `.inl` reappears anywhere, or if anything `#include`s one. That
    rule had no check at all: `.cursor/rules/cpp.mdc` used to *instruct* agents to put template
    definitions in `.tpp` files, which is a standing instruction to reintroduce exactly what this
    release removed.
  - The second fails if a shipped header defines a **strong external symbol** — a non-template,
    non-`inline` function or variable at namespace scope, an explicit *specialization* definition
    (which is not implicitly inline), or an out-of-line member definition. This is the hazard that
    outlived the extension: `qb-core` is one TU, so `Actor.h`/`VirtualCore.h` reach both the
    archive and every consumer TU, and one such definition links green here and fails at the
    *consumer's* link. The rule covers all 267 shipped headers, not just the six merge sites,
    because the audit had already measured every namespace-scope definition in them to be a
    template or `inline`, and that is the invariant worth freezing. Escape hatch:
    `// header-linkage: allow <reason>`, reason mandatory.
  - Each rule was validated against a real **2-TU + archive link** before being written down, and
    the guard's verdict matched `ld64` on all seven shapes tried. One candidate rule was deleted
    for failing that comparison: an explicit *instantiation* definition (`template int f<int>(int);`)
    is emitted COMDAT/weak — `nm -m` shows `weak external` against `external` for a plain function —
    and links clean, so it is not a violation. `dev/agent/header-rules-negative-control.sh` replants
    all thirteen cases (including a resurrected `Actor.tpp`, both anti-vacuous floors, and a bare
    escape hatch with no reason) and asserts each is rejected, on a copy under `$TMPDIR`.
- **`scripts/check-abi-fingerprint.sh` + the `abi-fingerprint` CI job — coverage for the link-time
  configuration fingerprint, which shipped with none.** The script arms one mismatch per axis
  (cache line, exceptions, coroutine debug, jthread source, and the raw `-I`/`-l` version case)
  and requires each to **fail at link** naming that axis's symbol, requires a matching consumer to
  link *and run*, and checks that the reference array is still emitted — on ELF that the
  `abi_fingerprint` section still carries `SHF_GNU_RETAIN` (`readelf -S` → `WAGR`) and that a
  mismatch still fails under `-Wl,--gc-sections`. It refuses to report success vacuously: an axis
  this host cannot flip is an explicit SKIP, and a run below the check floor fails. The job runs on
  **both** Linux and macOS, because the `--gc-sections` defeat that `retain` exists to stop is
  ELF-only, and carries a negative control that removes `retain` and requires the check to fail
  (verified on Debian 13 / GNU ld 2.44: section flags `WAGR` → `WAG`, the cache-line mismatch links
  cleanly again, check exits 1).
- **`QB_ABI_ANCHOR` (`qb/utility/abi.h`) on every process-wide identity anchor.** The entities that
  must exist exactly once per process — `qb::detail::_type_id_counter`, the router's `_disposers`
  table and its two registration statics, the `ServiceActor` registry (`VirtualCore::getServices`,
  `servicesMutex`, `_nb_service`), `qb::io::async::no_protocol()`, the coroutine frame pool
  (`live_frames`, `pool_alive`, `buckets`), the two watcher free-lists, `listener::current`,
  `VirtualCore::_handler`, `CoroutineScheduler::current_` / `owned_current_` and
  `VirtualCore::activation_deadline_ns` — are annotated `visibility("default")` so they keep
  coalescing when a consumer compiles `-fvisibility=hidden`. The macro is empty on MSVC: a Windows
  shared build needs the export-macro work first, and this is not a substitute for it.
  See [readme/7_reference/building.md](./readme/7_reference/building.md#one-instance-per-process).
- **A process-wide type-id registry (`qb::detail::_type_id_registry`).** `type_id_for<T>()`'s magic
  static is now a per-image *cache* of an id owned by a shared intrusive list, instead of being the
  identity itself. This is what closes the id-space fork below in the one case an annotation
  cannot: a block-scope static is not exportable. The list head is `nullptr`, i.e. constant
  initialisation — `Event.cpp` still emits **no** `__mod_init_func`, so nothing about the
  static-initialisation-order guarantee changes, and the routing path still reads one
  already-initialised local static.
- **`QB_LOG_DEBUG` / `QB_LOG_VERB` / `QB_LOG_INFO` / `QB_LOG_WARN` / `QB_LOG_CRIT`** — the prefixed
  spellings of qb's logging macros, and the only ones qb's own 138 call sites (and qbm's 94) now
  use. `QB_NO_LEGACY_LOG_MACROS` suppresses the unprefixed aliases.
- **`QB_CLOSESOCKET` / `QB_IOCTLSOCKET` / `QB_SD_RECEIVE` / `QB_SD_SEND` / `QB_SD_BOTH` /
  `QB_SD_NONE` / `QB_FD_TO_SOCKET` / `QB_OPEN_FD_FROM_SOCKET`** (`qb/io/config.h`) — the prefixed
  spellings of the socket-portability macros. `QB_LEGACY_SOCKET_MACROS` brings the unprefixed ones
  back.
- **`QB_EV_LIBEVENT_COMPAT`** (default `OFF`) — builds and installs the qev fork's libevent
  compatibility layer (`event.c`, `event.h`, `event_compat.h`).

- **A link-time configuration fingerprint (`qb/utility/abi.h`).** qb ships headers plus a compiled
  archive, and a handful of macros the *consumer* sets change the layout of public types in those
  headers, or the body of an inline entity the archive also defines. Nothing detected the
  disagreement — not the compiler (each translation unit is internally consistent), not the linker
  (vague-linkage bodies merge silently, winner by link order). Measured consequence of the worst
  one: an application built with `-DKNOWN_L1_CACHE_LINE_SIZE=128` (a **documented** public knob, and
  the true `hw.cachelinesize` on Apple Silicon) against a stock qb gets `sizeof(qb::Event)` 64 in
  one half and 128 in the other, and the coroutine frame pool overruns its block —
  `AddressSanitizer: heap-buffer-overflow`, after linking and running clean.
  Now the archive *defines* one symbol per ABI axis, named after the value it was built with
  (`qb_abi_cacheline_64`, …), and every translation unit that parses a qb header *references* the
  symbol named after its own value, so a mismatch is an **undefined symbol at link** naming the axis
  and the application's value. Unlike a CMake-side check it survives `add_compile_options()` and
  generator expressions added after `find_package()`, because it is in the header the compiler
  actually reads. Five axes, each with a measured layout or shared-body divergence: qb version,
  `KNOWN_L1_CACHE_LINE_SIZE`, `-fno-exceptions`, `QB_DEBUG_COROUTINES`,
  `QB_COMPAT_FORCE_THREAD_FALLBACK`. `NDEBUG` is deliberately **excluded** — it changes no layout
  (and `scripts/check-abi-macro-split.py` keeps it that way), and a Debug consumer against a Release
  archive is a supported, CI-tested configuration that an `NDEBUG` axis would break by default. The
  archive also carries its configuration as readable text (`strings libqb-io.a | grep '^qb-abi '`),
  which is the first time an installed qb records how it was built. See
  [readme/7_reference/building.md](./readme/7_reference/building.md#link-time-configuration-fingerprint).
- **`find_package(qbm-<name>)` packages for the qbm modules.** `qb_register_module()` now emits the
  install and export rules that make a module consumable from an installed tree — one package per
  module (`qbm-http`, `qbm-pgsql`, `qbm-redis`), so a downstream project writes
  `find_package(qbm-http CONFIG REQUIRED)` → `qbm::http` and gets `find_dependency(qb)` resolved
  inside. Headers install under `<prefix>/include/qbm/<name>/`, package files under
  `<prefix>/lib/cmake/qbm-<name>/`, and the target is spelled `qbm::<name>` identically in the build
  tree and the install tree. New `qb_register_module()` arguments: `EXPORT_EXTRA_TARGETS` (bundled
  non-imported targets the module links `PUBLIC`, which must travel in the same export set),
  `CONFIG_DEPENDENCIES` (a template configured into `qbm-<name>Dependencies.cmake` and included
  before the targets file, where a module re-creates the ad-hoc `IMPORTED` targets its export set
  names by string), and `INSTALL_CMAKE_FILES` (extra `Find<Pkg>.cmake` modules shipped beside the
  package config). Because a module ships a prebuilt archive compiled against one specific qb, the
  generated config hard-fails at configure time on a qb version *or* feature-flag
  (`QB_HAS_SSL` / `QB_HAS_QUIC`) mismatch rather than deferring the skew to a compile error.
- `QBM_INSTALL` option (defaults to `QB_INSTALL`) gating the module install/export rules above. The
  two are never usefully split: an installed `qbm-http` whose `find_dependency(qb)` has nothing to
  find is not a package.
- **`qb_add_executable(... REQUIRES <token>...)`** — capability gating for executables, identical in
  vocabulary (`ssl`, `quic`, `compression`) and resolved by the same helper as `qb_add_test` /
  `qb_add_benchmark`. **This is a build gate**: a target whose requirement is unmet is not created at
  all, so callers can test `if(TARGET ...)`, instead of the target being left to fail the build.
- `qb-io-test-unit-crypto-nossl-core`, covering the OpenSSL-free members of `qb::crypto`.
  Deliberately ungated — every other crypto test is `REQUIRES ssl` and therefore unregistered without
  OpenSSL, so this is the only crypto coverage a `QB_WITH_SSL=OFF` build gets.
- **`scripts/check-installed-headers.sh` — installed-header self-containment + entry-point LINK
  gate**, wired into `install-consume.yml` (the `qb` tree, under clang) and into the superproject's
  `package-consume.yml` (the `qbm` tree). Two phases against an **installed prefix**:
  *(1)* every installed header compiled **alone**, one TU whose entire content is
  `#include <that/header.h>`; *(2)* every public entry point **linked** into an executable that
  ODR-uses its headline API (`scripts/installed-entry-points/`, one header per file). Phase 2 exists
  because `-c` and `-fsyntax-only` both pass on a header that declares a member template no reachable
  TU defines — only the linker says so. The job that existed before this could see neither class: it
  compiles one TU, and that TU includes `<qb/actor.h>` **and** `<qb/main.h>`, the one combination in
  which both `qb::Actor::push<E>` and `forget_frame_if_current` resolve. It found 18 headers and
  4 entry points, all fixed below.
  `--hostile` adds the consumer-side half: `-I` instead of the `-isystem` CMake puts on an IMPORTED
  target, plus `-Wall -Wextra -Werror` and, on clang, `-Wundefined-func-template`. On qb the
  `-isystem` is not CMake's automatic behaviour but an explicit
  `INTERFACE_SYSTEM_INCLUDE_DIRECTORIES` in the export (`qb::nlohmann`, whose include dir *is* qb's
  whole public include root), so `IMPORTED_NO_SYSTEM` alone changes nothing — the script clears all
  three and then **asserts** the generated command line really says `-I`.
  Every `--tree` carries an anti-vacuous floor, and the excluded-header list is checked against the
  prefix so an exclusion cannot outlive the file it names.
- **`scripts/check-installed-headers-selftest.sh`** — negative controls for the above, run by CI.
  Plants one defect at a time in a **copy** of the prefix (missing include; undefined function
  template; a link-only failure that leaves phase 1 at 0 failures; a `-Wall` finding only `-I` can
  see; an impossible floor; a stale exclusion; an empty entry dir), requires a rejection, restores,
  and verifies the restore is byte-exact by sha256. A control the compiler structurally cannot run
  is reported `N/A` and counted separately — never as a pass.

### Changed
- **BREAKING — the `ag_` prefix on the coroutine sequence helpers is gone, with no alias** (recorded
  2026-09-20, from `qb/io/async/coroutine/generator.h`): `ag_take` / `ag_collect` became `take` /
  `collect_to_vector` over both generator kinds; the EAGER `ag_map` / `ag_filter` became
  `map_to_vector` / `filter_to_vector`, while the lazy `async_stream::map` / `filter` keep the plain
  names.
- **BREAKING — the mpsc functor drain is `consume_all(func[, scratch, chunk])`, was
  `dequeue(func, ret, size)`** (recorded 2026-09-20, from `qb/system/lockfree/mpsc.h`): the old
  spelling read as a bounded sibling of `dequeue(T *, size)` and is not, it drains every producer.
- **BREAKING — `async_stream::reduce(seed, f)`, was `reduce(f, initial)`, and the accumulator is no
  longer pinned to the element type** (recorded 2026-09-20, from `qb/io/async/coroutine/stream.h`):
  it matches the free `reduce(gen, init, reducer)`, `std::accumulate` and `std::ranges::fold_left`.
- **`qb::unordered_map` / `qb::unordered_set` carry `contains(k)`** (recorded 2026-09-20, from
  `qb/system/container/unordered_map.h`): a qb addition to the vendored ska fork, which predates
  C++20 -- the one place the drop-in-for-`std::unordered_map` promise used to fail.

- **`QB_ENABLE_NATIVE_ARCH`'s documented default was the inverse of the code, across the readme
  books, `INSTALL.md`, `README.md` and the `.cursor/` rules and skills.** The option is
  `option(... OFF)` ([`qbConfig.cmake` L152](https://github.com/isndev/qb/blob/4cdcf36b777143124fc7fa539009a58dc302a2b7/cmake/qbConfig.cmake#L152)) and has been — verified by running a bare
  `cmake -S qb -B tmp -DCMAKE_BUILD_TYPE=Release` with no preset, which yields `OFF`. There is no
  configuration in which `ON` is the default. Two files contradicted themselves within a few lines,
  and one stated the narrowest wrong version ("the `ON` default applies only to a raw `cmake -D...`
  build with no preset"), which is exactly the case that disproves it. The failure was silent in
  the way that matters: a reader wanting host tuning believed `release` already passed
  `-march=native`, a performance claim that was false with no diagnostic — and one troubleshooting
  entry mis-diagnosed "binary crashes on another machine" as native-arch, sending a SIGILL
  investigation down a dead end where the suggested fix is a no-op. `qbConfig.cmake` also carried
  two contradictory comment blocks on the same option; only one survives.
- **[INSTALL.md](./INSTALL.md) corrected in four places and extended in one.** The CI matrix
  advertised a Windows/MSVC row that is commented out in `.github/workflows/cmake.yml` (it would
  rebuild every dependency from source on each run); the table now marks it disabled and says why.
  The `QB_ENABLE_NATIVE_ARCH` default was wrong in the troubleshooting entry and implied a second
  time by the "common production configuration" example. The install was described as exporting the
  bundled `FindArgon2` / `FindNgtcp2` modules unconditionally — they ship only when the
  corresponding feature was enabled. And there is now a section on `share/qb/abi-fingerprint.txt`,
  which the page did not mention at all.
- **Citations re-pointed after the source moves in this release.** The `qbConfig.cmake`,
  `qbCompiler.cmake`, `qbDependencies.cmake`, `qbFunctions.cmake` and `VirtualCore.cpp` edits above
  shifted line numbers under ~150 `src:` citations across the readme books, `llm/` and
  `.cursor/`. Each was re-pointed and then *proved* by the digest baseline: the first cited line at
  the new coordinates must match the excerpt recorded when the citation was last hand-verified.
  138 verified that way, 0 mismatches; the handful that could not be proved mechanically (a range
  whose content genuinely changed, or a citation that had drifted before this release) were
  resolved by hand. Three of them were off-by-one, and two named the wrong subject entirely.

- **Every GoogleTest binary now runs with `--gtest_shuffle`** (`QB_TESTS_SHUFFLE`, default `ON`;
  `QB_TESTS_SHUFFLE_SEED` pins the order, `0` = seed from the clock, and GoogleTest prints the seed
  it used so any failure is reproducible). A suite whose result depends on declaration order is not
  measuring what it claims: `qb-core-test-unit-type-id-identity` reported `9 tests PASSED` in
  declaration order and segfaulted on half of the shuffle seeds. Measured fallout across the whole
  tree before enabling it: 355 test binaries × 3 seeds, exactly one order-dependent failure — the
  registry defect above.

- **`listener::current` is defined in the header, not in `listener.cpp`** — and the same for
  `VirtualCore::_handler`, `VirtualCore::_nb_service`, `VirtualCore::activation_deadline_ns` and
  `CoroutineScheduler::current_` / `owned_current_`. A `thread_local` (or `static`) **defined out of
  line** emits a symbol that is private to its image by construction — on Mach-O,
  `(__DATA,__thread_vars) non-external`. A host executable and a `dlopen`ed plugin that each
  statically link qb therefore got **two** `listener::current` on the *same thread*, with **no
  unusual flags at all**: measured `[HOST] &current=0xc24c28080 size()=2` vs
  `[PLUGIN] &current=0xc24c29880 size()=0`, in RTLD_LOCAL and RTLD_GLOBAL alike, so everything the
  plugin registered went into a loop nobody runs — silently. Defined `inline` in the header the same
  descriptor is *weak-external*, which dyld coalesces: after the change both images report the same
  address and the plugin's registration lands in the host's loop (`size()` 2 → 3). No API changed;
  `listener::current`, `VirtualCore::_handler` and the rest are spelled exactly as before.
- **The unprefixed socket-portability macros are off by default** (source-incompatible, see
  *Removed*). `qb/io/config.h` no longer defines `closesocket`, `ioctlsocket`, `SD_RECEIVE`,
  `SD_SEND`, `SD_BOTH`, `SD_NONE`, `FD_TO_SOCKET` or `OPEN_FD_FROM_SOCKET` unless
  `QB_LEGACY_SOCKET_MACROS` is defined.
- **The unprefixed `LOG_*` macros are aliases, and each is guarded by `#ifndef`.** A consumer who
  defines `LOG_INFO` before including qb now keeps their own definition. Before, qb replaced it,
  and the exact `-isystem` line qb's CMake package exports produced **zero warnings** while the
  consumer's log line stopped appearing. (With `-I` the same build reports
  `warning: 'LOG_INFO' macro redefined` — which is why the real integration never saw it.)
- **The qev fork no longer exports libevent's 24 unprefixed C symbols by default.** `event.c` — the
  libevent compatibility layer — is compiled and installed only under `QB_EV_LIBEVENT_COMPAT=ON`.
  `libqev.a` is on every consumer's link line (`qb::io` names `qb::qev` in its
  `INTERFACE_LINK_LIBRARIES`), so a consumer that also linked the real libevent got whichever
  `event_base_new` / `event_add` / `event_del` / … the archive order happened to pick, over two
  unrelated `struct event_base` layouts, with no diagnostic: measured, `-lfakeevent` before
  `libqev.a` ran the real one and after it ran qb's, both `rc=0`. Nothing in qb calls any of them
  (`nm -u libqb-io.a | grep -c '^ *_event_'` → 0). With the option off the real libevent now wins in
  **both** orders.
- **The qev fork's 35 `HAVE_*` autoconf macros are private to `libqev.a`.** `ev_config.h` is a
  public header (`ev.h` needs its `EV_USE_*` half, and `ev.h` is reached from `<qb/io.h>`), so it
  used to push qb's *build-host* answers — `HAVE_POLL 1`, `HAVE_KQUEUE 1`, `HAVE_EPOLL_CTL 0`,
  `HAVE_EVENTFD 0`, … — into every consumer translation unit, where a project running its own
  feature checks would read qb's answer instead of its own. The `HAVE_*` half is now gated on
  `QEV_BUILDING_LIBRARY`, which the `qev` target sets `PRIVATE`; the `EV_USE_*` half stays public
  and ungated, because a split *there* is the silent header/library divergence the generator's own
  comment warns about.

- **`qb::unordered_map` and `qb::unordered_set` are now unconditional aliases for
  `ska::unordered_map` / `ska::unordered_set`.** Since 2020 (`e88a597c`) they resolved to `ska::`
  under `NDEBUG` and to `std::` otherwise, which made the *identity and layout* of a public type
  depend on a build macro: `sizeof(qb::unordered_map<int,int>)` measured 32 with `NDEBUG` and 40
  without, and both templates are data members of public classes (`qb::VirtualCore`, `qb::Main`,
  `qb::router::*`) and of qbm's public headers. A consumer compiled **without** `NDEBUG` --
  `CMAKE_BUILD_TYPE=Debug`, or simply *unset*, which is CMake's default -- against a Release-built
  libqb read a `ska` map through `std` layout and aborted at run time with
  `std::overflow_error: __next_prime overflow`. Release builds are unaffected (that is the
  implementation they already used); Debug builds change container implementation, so a debugger's
  `std::unordered_map` pretty-printer no longer applies to these two aliases. Both are node-based:
  references and pointers to elements survive a rehash, as before.
- **BREAKING — `qb::Event::id_type` is now `qb::EventId` (a `uint16_t`) in *every* build mode.**
  It used to be `EventId` under `NDEBUG` and `const char *` otherwise, and `Event::type_to_id<T>()`
  changed return type with it. That is the same defect as the `qb::unordered_map` entry above, on
  the type that keys event routing: the header put `id` at offset 6 (2 bytes) in Release and offset
  8 (8 bytes, 8-aligned) in Debug, so `dest`/`source` sat at bytes 8/12 versus 16/20. Cross-core
  events are **memcpy-relocated** — `VirtualCore` reinterprets the wire buffer straight to
  `Event *` — so a consumer compiled with the other `NDEBUG` than the installed `libqb-core` read
  `dest` out of the payload and routed to a garbage `ActorId`. It did not crash: measured
  end-to-end, a Debug consumer against a Release libqb-core compiled, linked, reported the same
  `sizeof(qb::Event)` (64, unchanged in every mode) and delivered **0 of 10** events, silently.
  Release builds are byte-for-byte unaffected: the enqueue site `Pipe::push<T>()` and the
  steady-state dispatch loop of `VirtualCore::__receive_events__` are instruction-for-instruction
  identical to 2.6. Debug gets *faster*, not slower: the router key stops being a `const char *`,
  so `std::hash<const char *>` — a real call chain at `-O0` — becomes identity hashing. Measured
  directly on the dispatch lookup at `-O0` over a 211-type table (the real event-type count in this
  repo), 9 interleaved rounds: the 16-bit key is faster in **9 of 9**, median −51 %. At engine level
  that is −11 % ns/event on `messaging-api-oneway`, measured during the evaluation that recommended
  this change rather than re-derived here. Debug also
  regains 48 bytes of first-bucket payload capacity where it had 40.

  **What breaks, and only in Debug**, while a Release-only CI stays green: code that stored an
  `Event::id_type` in a `const char *`, printed it as a string, or wrapped it in its own
  `#ifdef NDEBUG`. Fix by using the id as the 16-bit integer it now is, and by taking the name from
  the new API below. See [the migration guide](./readme/6_guides/migration_guide.md#part-4--eventid_type-is-now-one-type-in-every-build-mode).
- **`qb::Event::type_to_name<T>()` and `qb::event_type_name(id)`** replace the readable name that
  the Debug-only `const char *` id used to provide by *being* the name. `type_to_name<T>()` returns
  `typeid(T).name()` (a link-time constant, Itanium-mangled — exactly what Debug printed before);
  `event_type_name(id)` reverse-resolves a runtime `Event::getID()` through a side registry filled
  when the id is assigned, returning `"<unregistered>"` for an id no type owns. Both are available
  in **every** build mode, so Release log lines gain a name they never had:
  `event[41]` → `event[N2qb9KillEventE#41]`. The registry is a direct-indexed table with one slot
  per `TypeId`: O(1), no allocation, no mutex, and nothing on a routing path reads it.
- **BREAKING — `qb::type_id<T>()`, `qb::Event::type_to_id<T>()` and `qb::detail::type_id_for<T>()`
  now require `T` to be a complete type in every build mode.** They reach `typeid(T)`
  unconditionally (that is what fills the name registry). Compiled against the 2.6 headers, both
  `NDEBUG` settings: `qb::type_id<T>()` — the path `ServiceActor<Tag>` and `getServiceId<Tag>()` go
  through — accepted an incomplete `T` in **both** modes, so this is a new error everywhere, not a
  Debug-only surprise. (`Event::type_to_id<T>()` already rejected one, but only in Debug, where it
  called `typeid(T).name()` directly.) Nothing in qb, qbm or the examples breaks — every
  `ServiceActor` tag here is defined — but the documented spelling
  `class S : public qb::ServiceActor<struct MyTag>` **stops compiling**: an elaborated-type-specifier
  declares `MyTag` without defining it. Write `struct MyTag {};` first. The paths that newly require
  completeness are the ones that never construct or size `T`: `ServiceActor<Tag>`,
  `Actor::registerIndex<Tag>` / `getServiceId<Tag>`, `Actor::require<T>` / `is<T>`,
  `qb::require<T>`, `ActorProxy::getType<T>`, and `router::*::unsubscribe<T>`.
- **New configure-time coherence gate: `QB_ABI_UNORDERED_MAP`.** `cmake/qbConfig.cmake` now
  publishes a token naming which implementation those aliases resolve to, and a prebuilt qbm module
  records the value it was compiled against. `find_package(qbm-<mod> CONFIG REQUIRED)` fails, naming
  both sides, if they disagree -- so a future public type whose identity is picked by a build macro
  breaks the configure rather than the process. Sits beside the existing version and
  `QB_HAS_SSL`/`QUIC`/`COMPRESSION` skew checks in `cmake/qbmModuleConfig.cmake.in`.
- **One install/export rule for qb and every qbm module: `qb_install_package()`, new in
  `cmake/qbPackage.cmake`.** The same job used to be implemented twice — hand-rolled in
  `CMakeLists.txt` for qb, and again as `_qb_module_install_rules()` in `qbFunctions.cmake` for a
  module — and no single function could have served both, because a module's install root was its
  whole *repository*, re-rooted onto `<includedir>/qbm/<name>` and filtered by an eight-term
  blacklist (`tests|readme|docs|scripts|cmake|examples|benchmarks|not-qb`) of everything under it
  that was not a header. Putting the modules on the same `src/`-is-the-include-root rule as qb
  deleted the blacklist, the re-rooting and the second implementation together: the header rule is
  now one directory copied verbatim onto another, byte-identical on both sides, and the only
  exclusion left anywhere is qb's own (stduuid's vendored Catch2). `_qb_module_install_rules()` and
  `_qb_module_include_roots()` are gone; `qb_package_include_root()` is now the single place that
  decides the build-tree/install-tree include pair, so `$<BUILD_INTERFACE:>`,
  `$<INSTALL_INTERFACE:>` and `install(DIRECTORY)` cannot drift apart.
  **Nothing a consumer writes changed, and nothing the install produces changed**:
  `find_package(qb CONFIG)` → `qb::core`/`qb::io`, `find_package(qbm-http CONFIG)` → `qbm::http`
  resolving qb via `find_dependency(qb)`, and the installed tree is file-for-file identical
  (verified by installing before and after into two prefixes and diffing: 398 entries, 289 headers,
  12 licence files, zero difference). The qb-version-and-feature skew gate in
  `qbmModuleConfig.cmake.in` is untouched.
- **The source tree is laid out around one rule: `src/` *is* the include root.** `include/` and
  `source/` are gone. What a consumer types after `#include <` is now exactly what is under `src/`,
  with each header's implementation beside it — `src/qb/core/Actor.h` next to `src/qb/core/Actor.cpp`,
  `src/qb/io/tcp/socket.h` next to `src/qb/io/tcp/socket.cpp` — and the vendored forks under
  `src/qb/vendor/`. Tests moved out of the libraries and now sit beside the include root at
  `tests/core/` and `tests/io/`, so a test header cannot be swept into the install.
  **No consumer-visible spelling changes**: `<qb/core/Actor.h>` is unchanged, and the installed tree
  is byte-for-byte what it was — `<prefix>/include/qb/…`. The in-tree path and the installed path are
  now the same string, which is the point: the build interface and the install interface can no
  longer drift apart. Affects only somebody who names qb's internal directories directly (a patch, a
  vendoring script, an `-I` into `qb/include`); `CMAKE_INSTALL_INCLUDEDIR`, `find_package(qb)` and
  `add_subdirectory(qb)` are unaffected. `QB_INCLUDE_DIR` now points at `<qb>/src` and
  `QB_SOURCE_DIR` at `<qb>/src/qb`.
- **The vendored libev fork is now `qev`: its own directory, header names, CMake target and C symbol
  space.** `qb/vendor/ev/` → `qb/vendor/qev/`, `ev.h`/`ev++.h` → `ev.h`/`ev++.h`
  (likewise `ev.c`, `ev_vars.h`, `ev_wrap.h`, the generated `ev_config.h` and the backend
  sources), so a consumer writes `#include <qb/vendor/qev/ev++.h>`. The CMake target `ev` is `qev`,
  `qb::ev` is `qb::qev`, `ev::ev` is `qev::qev`, and the archive is `libqev.a`. All 58 exported
  `ev_*` symbols — and the types and macros they are built from — are `ev_*`.

  This fixes a **silent** failure: qb's event loop and a system libev define the same 58 names, so
  linking both into one binary succeeded with **exit 0 and no diagnostic** and the winner was decided
  by command-line order alone. `-fvisibility=hidden` cannot close it, because `ev++.h`'s inline
  members put the undefined `ev_*` references in the *consumer's* object file; only renaming does.

  **Not renamed, deliberately:** the 24 `event_*` functions and libevent's `struct event` members
  (`ev_fd`, `ev_events`, `ev_callback`, …) — those *are* libevent's API, and `event.h`,
  `event_compat.h`, `event.c` keep their names for the same reason. So `libqev.a` exports 57 owned
  `ev_*` functions, `ev_default_loop_ptr`, and 24 unowned `event_*`: a chosen exposure that only
  matters to a binary that also links a real libevent. The `EV_*` macros (`EV_READ`, `EV_WRITE`,
  `EV_MULTIPLICITY`, the `QB_EV_*` CMake options) are unchanged, as is the `ev::` C++ namespace.
  Nothing was removed: every file in the fork is still there and still built.
- **`QB_VERSION_NUM` is computed from the version macros instead of being written out by hand.**
  `<qb/io/config.h>` had it frozen at `0x020600`, so the documented hex form of the version stayed on
  2.6.0 while `QB_FRAMEWORK_VERSION` moved. It is now
  `((QB_VERSION_MAJOR << 16) | (QB_VERSION_MINOR << 8) | QB_VERSION_PATCH)`, sourced from the same
  `cmake/qbConfig.cmake` values as every other version string.
- **`scripts/doc-lint.sh` validates the *value* of the `Verified-against:` markers**, not merely that
  they exist. Existence was all it ever checked, which is how 129 pages across this repo and the three
  qbm modules sat at `qb 2.6.0` through two version bumps without anything failing. The expected
  version is read from `cmake/qbConfig.cmake`; a version the script cannot determine is a hard stop
  (exit 2) rather than a skip, because a lint that quietly passes when it cannot find its expected
  value is indistinguishable from the unchecked marker it replaced. A missing marker remains a
  warning; a *wrong* one now fails.
- **New CI job `ubuntu-abi-sentinel-sweep`** (in `cmake.yml`), driving the new
  [`scripts/check-cross-compiler-statics.sh`](./scripts/check-cross-compiler-statics.sh). It compiles
  one probe translation unit with **both** `clang++` and `g++`, lists every function-local entity out
  of each object file (`_ZZ…`, `_ZGVZ…`), and fails when a symbol present in one is the other's symbol
  plus an ABI-tag suffix. That is the only check that can see the `B5cxx11` class fixed above: the
  matrix cannot, however many rows it grows, because every row compiles the tree with ONE toolchain
  and the defect only exists where two meet in one binary — and macOS/libc++ has no cxx11 tag at all.
  The job carries its own negative control: it reverts both sentinels in a scratch copy, requires the
  sweep to exit **exactly 1** with a divergence reported, and restores. Requiring 1 rather than
  "non-zero" is deliberate — a botched revert that merely breaks the probe exits 2, and scoring that
  as a detection is a false pass that was measured while writing the job. Seconds, no qb build.
- **CI workflows target `main` and `develop`.** `cmake`, `coverage`, `doc-lint`, `format-check`,
  `sanitize` and `sanitize-thread` all filtered on a `c++23` branch that no longer exists, so six of
  the seven workflows had silently stopped running; only `install-consume` was live. They now use the
  same `push: [main, develop]` / `pull_request: [main]` triggers it already had.
- **`<qb/io/crypto.h>` now compiles without OpenSSL.** It used to open with
  `#error "missing OpenSSL Library"`, which gated the *entire* file — including members of
  `qb::crypto` that call no OpenSSL API. The hex codec in particular is what the PostgreSQL `bytea`
  wire format is built on, so a cleartext (`QB_WITH_SSL=OFF`) build of `qbm-pgsql` could not compile
  at all. The gate is now per-member: `to_hex_string`, `hex_value`, `hex_to_string`, `xor_bytes` and
  `constant_time_compare` are always declared, and are defined in the new `crypto_core.cpp` compiled
  unconditionally; every OpenSSL-backed member is removed from the class in a no-SSL build, so misuse
  now fails at the **call site** (`no member named 'md5' in 'qb::crypto'`) rather than at this header.
- `<qb/io/crypto_jwt.h>` carries its own `#ifndef QB_HAS_SSL` → `#error`. JWT is HMAC, RSA and ECDSA
  all the way down and has no OpenSSL-free subset; the check moved here from `crypto.h`, which used
  to cover this case only as a side effect of gating everything.

### Removed

- **BREAKING — the vendored `modules/nlohmann/json.hpp` (25,712 lines). qb no longer ships a copy
  of nlohmann/json, and a consumer must now provide one.** This is a public-contract change,
  because `qb::json` **is** `nlohmann::json`: the type crosses qb's API (`qb/json.h` also defines
  `to_json`/`from_json` for `qb::uuid`), so the dependency was always the consumer's too — it was
  merely hidden while qb happened to install a header for them.

  *Why.* The vendored file declared `NLOHMANN_JSON_VERSION_MAJOR/MINOR/PATCH = 3/12/0` but was an
  untagged post-3.12.0 `develop` snapshot: **450 added / 264 removed lines** against the `v3.12.0`
  tag (`git diff --numstat` against `single_include/nlohmann/json.hpp` at that tag). nlohmann
  guards against version mixing with an inline namespace whose name encodes the version, and that
  machinery was **byte-identical** to the real 3.12.0's — so our copy emitted the *same*
  `nlohmann::json_abi_v3_12_0` tag over a *different* set of definitions. A program linking qb and
  a genuine 3.12.0 therefore got one inline namespace spanning two definition sets: an ODR
  violation no linker diagnoses, because the guard that exists to turn version mixing into a link
  error instead certified the two as identical. The label lied, so the protection did not protect.
  Deleting the copy removes the lie; a `FetchContent`ed one is by construction the version its
  macros claim.

  *And the include root.* `<prefix>/include` is now exactly **`qb`** (`qb qbm` for the workspace
  package) on every host. It previously gained an `nlohmann/` directory or not depending on whether
  the *build* machine happened to have a system `nlohmann_json` — a host-dependent installed
  surface a packager cannot control, and the collision that made `brew link` fail against a
  distro's own `nlohmann-json` package. `nlohmann` is a name qb has no business claiming in a
  consumer's include namespace.

  *Migration.* Install nlohmann/json (`brew install nlohmann-json`,
  `apt install nlohmann-json3-dev`, `vcpkg install nlohmann-json`, …) before configuring qb, and —
  if you consume an installed qb — make it resolvable to `find_package(qb)`, whose generated config
  now calls `find_dependency(nlohmann_json 3.11)` **unconditionally**. No source change is required:
  `qb::json` and every alias in `qb/json.h` are unchanged, and `#include <nlohmann/json.hpp>` still
  resolves — from the real package rather than from qb's prefix. Builds that only compile and test
  need do nothing: with no system copy, `AUTO` fetches the pinned `v3.12.0`
  (`QB_NLOHMANN_GIT_TAG`). Producing an *installable* qb does require a real system package, and
  says so at configure time rather than failing later: a fetched nlohmann belongs to no export set,
  so `install(EXPORT qbTargets)` would abort with `requires target "nlohmann_json" that is not in
  any export set`, and installing its headers would simply put `nlohmann/` back in the include
  root. The same reasoning zlib already carried in `qbDependencies.cmake`.

  Two consequences worth noting for packagers: `share/licenses/qb/third-party/nlohmann/LICENSE.MIT`
  is gone (qb no longer redistributes the header, so it has no notice obligation to discharge —
  the [THIRD-PARTY-NOTICES](./THIRD-PARTY-NOTICES) entry went with it, and the vendored-unit count
  in `scripts/check-vendor-attribution.py` drops from 8 to 7), and the
  `share/qb/abi-fingerprint.txt` field `system_nlohmann=<bool>` is replaced by
  `nlohmann=<version>` — the boolean could no longer vary, while the version both varies and is
  what a packager needs, since nlohmann encodes it in that inline namespace.

- **All four installed `.tpp` headers — `<qb/core/Actor.tpp>`, `<qb/core/VirtualCore.tpp>`,
  `<qb/core/Pipe.tpp>` and `<qb/core/Main.tpp>`. Source-incompatible for anyone who includes one
  by name.** `.h` is now the only header extension in qb. Not one line of code was deleted: every
  template body moved, byte-for-byte, into the `.h` that declares it — `VirtualCore.tpp` and
  `Main.tpp` to the tails of `VirtualCore.h` and `Main.h`, `Pipe.tpp` to the tail of `Pipe.h`, and
  `Actor.tpp` to the tail of **`VirtualCore.h`**, not `Actor.h`.

  That last one is the whole point, and it is why a second file never was the fix. Sixteen of
  `Actor.tpp`'s bodies name `VirtualCore::` in a nested-name-specifier and so need a *complete*
  `qb::VirtualCore`; `VirtualCore.h` includes `Actor.h`, so an `#include "VirtualCore.h"` at
  `Actor.h`'s tail is a guard no-op and the class is still incomplete there. What a `.tpp` was
  reaching for was never a file — it was a **position**, and the position is the tail of the
  header that closes the cycle. Two supporting moves fall out of the same reasoning:
  `service_event_type` moved from [`Actor.h` L141-L142](https://github.com/isndev/qb/blob/8be422305460913166857014f98d834a9d106087/src/qb/core/Actor.h#L141-L142) to [`Event.h` L696](https://github.com/isndev/qb/blob/861356a12ad717f7e1699b85eaed0d645b97c663/src/qb/core/Event.h#L696) (Pipe.h is included *from*
  [`Actor.h` L50](https://github.com/isndev/qb/blob/8be422305460913166857014f98d834a9d106087/src/qb/core/Actor.h#L50), 91 lines before the concept was declared, so a body in Pipe.h could never see it),
  and `Pipe.h` gained `<qb/system/event/router.h>`, which `Pipe.tpp` had silently borrowed from
  its includer — it carried no includes at all.

  **Migration.** A consumer that includes only `<qb/core/Actor.h>` and calls `push<E>()` already
  failed to link before this change, and still does; what changes is the remedy. `#include
  <qb/core/Actor.tpp>` becomes `#include <qb/core/VirtualCore.h>` — or, better, include an
  umbrella (`<qb/actor.h>`, `<qb/main.h>`, `<qb/patterns.h>`), which is the supported entry point
  and needs no edit at all. Every umbrella was rewired here, so nothing in qb, qbm or examples
  changed at a call site.

  **There was never a multiple-definition defect to preserve.** All 41 definitions across the four
  files are templates, i.e. vague linkage: a forced-instantiation probe emitted 136 weak-external
  and exactly one strong-external symbol per TU, and that one was the probe's own function. Zero
  hits for "multiple definition" / "duplicate symbol" across 802 commits. What *is* real is
  latent, and it survives the rename: these bodies are reached by both `libqb-core`'s single
  amalgamated TU and every consumer TU, and an include guard is per-TU. One non-template,
  non-`inline` definition added to them is an instant duplicate symbol — measured again on the
  merged header, two consumer TUs plus the archive: `duplicate symbol 'qb::actor_tpp_helper(int)'`
  → `ld: 1 duplicate symbols`, where the same two TUs link clean without it. The `.tpp` extension
  used to be the signal that only templates go there; a banner at each merge site says so now, and
  because a comment is not a guard, **`scripts/check-header-linkage.py`** enforces it: no shipped
  header may define a strong external symbol, over all 267 headers rather than only the six merge
  sites. `inline` is not a workaround — it makes the link succeed and leaves N definitions of one
  entity in the program, the identity-duplication class this release spent a whole step fixing.

  Verified by **linking**, not by `-fsyntax-only` or `-c` (both of which pass on precisely this
  defect): against an installed prefix, 143 headers each compile alone and all 18 entry points
  compile *and link* under `-I -Wall -Wextra -Werror -Wundefined-func-template`. The matrix keeps
  a `<qb/main.h>`-first entry point on purpose — the `Actor` cycle failure is invisible from
  `<qb/actor.h>` and only appears through `<qb/main.h>`. `qb_core_VirtualCore_h.cpp` now ODR-uses
  `push<E>` and `registerEvent<E>` so the new contract is asserted by a TU whose only qb include
  is that header, rather than only through the four umbrellas.

  `install(... PATTERN "*.tpp")` **stays**, but as a net rather than a dependency: `qbm-http`'s
  `routing/router.tpp` — the last `.tpp` in the tree — was merged into `router.h` in the same
  release, so the pattern now matches nothing. It is kept because the rule is shared with
  `qb_register_module()` and the failure it prevents is silent at configure *and* install time,
  surfacing only in a downstream consumer's first translation unit.

- **The unprefixed socket-portability macros, from the default configuration.** `closesocket`,
  `ioctlsocket`, `SD_RECEIVE`, `SD_SEND`, `SD_BOTH`, `SD_NONE`, `FD_TO_SOCKET` and
  `OPEN_FD_FROM_SOCKET` are no longer defined by `<qb/io/config.h>` unless
  `QB_LEGACY_SOCKET_MACROS` is defined; use the `QB_`-prefixed spellings. An `#ifndef` guard was
  measured to be **insufficient** for this set, which is why the default flipped rather than merely
  gaining a guard: `closesocket` and `ioctlsocket` are *function* names, so a consumer who writes
  `static int closesocket(int)` passes `#ifndef closesocket` and then has every one of their calls
  rewritten to `close` by an object-like macro — their function was never entered. Nothing in qb,
  qbm or examples used the unprefixed spellings.
- **`<qb/vendor/qev/event.h>` and `<qb/vendor/qev/event_compat.h>` from the default install.** They
  declare libevent's API over an incompatible `struct event_base`, and the bodies behind them are
  only built under `QB_EV_LIBEVENT_COMPAT=ON`, which also reinstates the headers.


- **`<cube.h>`**, the legacy whole-framework umbrella header (guard `QB_QB_H`; just `qb/actor.h`,
  `qb/io.h` and `qb/main.h`). **This removes a name from the installed public surface.** It was dead —
  nothing in the tree ever included it — and it was the last generic top-level name in the installed
  include root, which is now exactly `qb/` — the bundled nlohmann copy that used to add a second name
  there was deleted in this same release, and the `install-consume` CI job now accepts that one value
  and no other. qb has no whole-framework convenience header:
  include the entry points directly (`qb/actor.h` + `qb/main.h` for qb-core, `qb/io.h` for qb-io).
- **`qb/io/system/sys__inet_compat.inl`**, and with it the `#if QB__HAS_NTOP` fallback branch in
  `qb/io/system/sys__socket.h` that declared `inet_ntop` / `inet_pton` for it. The bundled fallback
  was dead and unbuildable three times over: its `#include` resolved from no include path, it opened
  `qb::inet::ip::compat` rather than the `qb::io::inet::ip::compat` that declared the functions, and
  its only gate (`QB__HAS_NTOP == 0`) is reachable solely on a pre-Vista Windows target that cannot
  host C++20 — so the declarations could only ever have produced a link error. Every platform qb
  builds on provides both functions natively, and `qb::io::inet::ip::compat` is now a pure re-export.
  The file sat in the public header tree but was never shipped (qb's install rule matches `*.h`,
  `*.hpp`, `*.tpp` and `*.inl` — [`qbPackage.cmake` L162-L165](https://github.com/isndev/qb/blob/4cdcf36b777143124fc7fa539009a58dc302a2b7/cmake/qbPackage.cmake#L162-L165); the last two now match nothing, this
  release having retired both extensions). `QB__HAS_NTOP` itself is kept as a published
  feature-test macro.
- **`SO_NOSIGPIPE` is no longer defined on Linux.** `<qb/io/config.h>` — an **installed public
  header** — carried `#if defined(__linux__)` / `#define SO_NOSIGPIPE MSG_NOSIGNAL`: a socket
  *option* name bound to a message *flag* value. Linux has no such option; measured, the resulting
  `setsockopt(SOL_SOCKET, 0x4000, …)` returns `-1` / `ENOPROTOOPT`. The failed call was never the
  damage. The portable idiom forks on the name — `#ifdef SO_NOSIGPIPE` → `setsockopt` per descriptor,
  `#else` → `MSG_NOSIGNAL` per call — so defining it sent a Linux consumer down the BSD branch and
  away from the one mechanism that works there, reproducing in the consumer exactly the SIGPIPE hole
  fixed above. `SO_*` is reserved to `<sys/socket.h>` besides. **Source-incompatible** for code that
  names `SO_NOSIGPIPE` on Linux, which now fails to compile — the truthful outcome, since the option
  does not exist. Nothing in qb read it there (both `defined(SO_NOSIGPIPE)` sites in the tree already
  spell `&& !defined(__linux__)`), so no behaviour changes on any platform.
- `std::to_string(const uuids::uuid &)` from the vendored stduuid header — a local addition, not
  upstream. Adding a *declaration* to namespace `std` is undefined behaviour ([namespace.std]/2
  permits only an explicit specialisation for a program-defined type, which is what the neighbouring
  `std::hash<uuids::uuid>` is), and it was never needed: `uuids::to_string` is found by ADL for an
  unqualified call, and every call site in the tree already spells it `uuids::to_string`.
  **Source-incompatible** for code that called `std::to_string(uuid)`.

### Fixed

- **The cross-core relocation guard aborted intermittently on payloads that are perfectly
  relocatable.** `qb-core-test-system-shutdown-saturation` aborted **2/30** standalone on Linux
  (Debug, libstdc++, no sanitizer) with
  `assert(false && "qb: event payload is not trivially relocatable")`. It was the guard, not the
  payload. `SharedCoreCommunication::send`'s `event_points_into_itself` has to scan the whole
  `bucket_size * 64` range — that is what cross-core delivery `memcpy`s — but an event's payload
  does not WRITE that whole range, and the unwritten bytes come out of an outbound pipe that is
  rewound and reused event after event over heap memory the allocator recycles. Instrumented and
  measured on the aborting runs: a 64-byte `HeavyEvent` whose live members end at offset 52, with
  the offending word at **offset 40** (the dead tail of a heap-backed `std::string`'s inline SSO
  buffer, `[40,48)`) and at **offset 56** (tail padding after the last member, `[52,64)`), while the
  payload's only pointer — the string's `data()` at offset 16 — correctly addressed the heap.
  Every event-construction site (`Pipe::push`, `Pipe::allocated_push`, `VirtualCore::push<T>`,
  `VirtualCore::send<T>`) now prepares the bucket range through `qb::detail::prepare_event_storage`
  before the payload is constructed into it, so the only way a word inside the range can address the
  range is if the payload wrote it — which is exactly the hazard. Debug-only: the guard is
  `#ifndef NDEBUG`, and release must not pay a per-event `memset` for a check it does not compile
  in. Pinned by `RelocatablePayload.EventStorageIsPreparedSoDeadBytesCannotTripTheGuard`, which
  poisons a pipe slot, asserts the next event lands in the *same* slot, and requires its dead bytes
  to read zero — 12/12 poison bytes before the fix, 0 after. Soak after the fix: **0/30** standalone
  and **0/20** under load on both `dev-cxx23` and `feature-gates`. Why nothing else saw it: `release`
  compiles the guard out, ASan's deterministic allocation fill masks the stale bytes, and macOS
  libc++ recomputes a short string's `data()` from `this`, so the whole class is structurally
  invisible there.
- **`listener::clear()`'s deferred-queue drain had no covering test.** The swap-before-drop fix was
  right by construction — releasing a deferred closure runs arbitrary destructors, and a captured
  `shared_ptr` whose teardown calls `defer()` again is a `push_back` into the `std::deque` that
  `clear()` is halfway through destroying — but reverting it left the whole macOS `sanitize` suite
  green, so a future revert would have landed silently. `qb-io-test-unit-listener-clear-reentrant-defer`
  counts captured state instead of waiting for a crash: on libstdc++ the re-entrant closure is
  constructed into storage the same `clear()` then deallocates without destroying it, so it leaks
  with no diagnostic.
- **`QB_BUILD_BENCHMARKS=ON` with `QB_BUILD_TESTS=OFF` built zero benchmarks and reported success.**
  The benchmarks live *under* `tests/core/benchmark` and `tests/io/benchmark`, and those trees were
  `add_subdirectory`'d only inside `if (QB_BUILD_TESTS)`, so `qb_add_benchmark` was never reached.
  The configure summary still printed `- Benchmarks: ON` and `Google Benchmark: TRUE`, and the
  dependency was still fetched and linked — the build paid for it and produced nothing. No preset
  could see it, because the one preset that enables benchmarks (`benchmarks`) also has tests on.
  The gate is now `QB_BUILD_TESTS OR QB_BUILD_BENCHMARKS`, with the unit/system trees carrying their
  own `QB_BUILD_TESTS` gate. Measured: 0 executable targets before, **45** after.
- **A `QB_INSTALL=OFF` build still installed one qb header into the consumer's prefix.**
  `src/qb/vendor/qev/CMakeLists.txt` emitted `install(FILES ${QB_EV_CONFIG_OUT} ...)` for the
  generated `ev_config.h` outside any `QB_INSTALL` guard — the only `install()` in the whole
  embedded-qb subtree that sat outside it. So `cmake --install` of a `QB_INSTALL=OFF` build (every
  dev preset, and every parent reaching qb via `add_subdirectory()`/`FetchContent`) silently
  deposited `include/qb/vendor/qev/ev_config.h`, exit 0, no diagnostic — precisely the leak the
  option exists to prevent, and the host-probed generated header is the worst single file to leak.
  Measured: 1 file installed before, **0** after.
- **`find_package(qb)` permanently polluted the consumer's `CMAKE_MODULE_PATH`.**
  `qbConfig.cmake.in` appended its own directory for the Argon2 and QUIC `Find` modules and never
  restored it (twice, when both features were on), with no dedup. Because the append ran *during*
  `find_package(qb)`, qb's entry sat **ahead of** any module dir the consumer appended afterwards —
  so a consumer's own `FindArgon2.cmake` / `FindNgtcp2.cmake` was silently shadowed by qb's for the
  rest of their configure. Exit 0, no diagnostic. This is the same defect `qbmModuleConfig.cmake.in`
  was written to prevent and which CI already gated — but that gate covered `qbm-httpConfig.cmake`
  only, and this one leaks on the **success** path. `package-consume.yml` now gates
  `qbConfig.cmake` too, with the same negative control (delete the guard, require the probe to
  catch it).
- **`qb_check_cpp_features()` probed at the compiler's default standard, and one wrong answer
  shipped in the package's public interface.** `CMAKE_CXX_STANDARD` is only set globally when qb is
  top-level, and nothing set `CMAKE_REQUIRED_*`, so in every embedded build — which includes this
  superproject and every `FetchContent` consumer — the seven `check_cxx_source_compiles` probes
  compiled with no `-std=` at all, i.e. C++14 on Apple Clang and GCC. Six of the seven failed for
  want of a flag rather than a feature (`error: no member named 'optional' in namespace 'std'`);
  the survivor, `QB_HAS_STRING_VIEW` (libc++ exposes `<string_view>` pre-C++17), then reached
  consumers inside `qbTargets.cmake`'s `INTERFACE_COMPILE_DEFINITIONS`. Two hosts with different
  default standards therefore produced packages with different public compile definitions. The
  probes now run at `QB_CXX_STANDARD`, set in function scope so nothing leaks.
- **Multi-config generators: a hard error in the superproject, a silent bogus cache standalone.**
  `set_property(CACHE CMAKE_BUILD_TYPE ...)` is a hard error when the cache entry does not exist,
  which killed every `Ninja Multi-Config` / `Xcode` configure of the superproject outright. In
  *standalone* qb the same missing guard was silent instead: the multi-config test used
  `CMAKE_CONFIGURATION_TYPES`, which the generator does not populate until `project()` runs — and
  this file is `include()`d before it — so the guard was always true and qb wrote
  `CMAKE_BUILD_TYPE=Release` into a cache that also carried
  `CMAKE_CONFIGURATION_TYPES=Debug;Release;RelWithDebInfo`, exactly the state its own comment says
  must never happen. Both now test the `GENERATOR_IS_MULTI_CONFIG` global property, which *is* set
  pre-`project()`. The per-config output-directory loop, dead for the same reason, works again.
- **`QB_WITH_LOGGING=OFF` with `QB_STDOUT_LOGGING=ON` did not compile.** Each macro in the
  `QB_STDOUT_LOGGING` branch of `io.h` was defined with a trailing semicolon, so
  `if (…) QB_LOG_INFO(x); else` expanded to `if (…) stmt;; else` and orphaned the `else`:
  `VirtualCore.cpp: error: expected expression`. The sibling no-op branch already used
  `do {} while (false)`, which is why plain `QB_WITH_LOGGING=OFF` built. All five macros now use the
  same `do/while` form. Blast radius measured, not assumed: exactly one call site across qb, all
  three qbm modules and `examples/`. `QB_WITH_LOGGING=OFF` alone also emitted two
  `-Wunused-lambda-capture` warnings on Apple Clang, where the captured `this` is read only by a
  log statement that compiles to nothing; both are gone.
- **`cmake/FindArgon2.cmake` could never satisfy a version request, and searched hard-coded host
  prefixes with no hints.** Upstream declares the version as an *enum member*
  (`ARGON2_VERSION_NUMBER = ARGON2_VERSION_13`), not a `#define`, so the old regex matched nothing
  on any real installation, `ARGON2_VERSION_STRING` was always empty, and `-- Found Argon2: `
  printed a blank version. An empty `VERSION_VAR` is not benign:
  `find_package_handle_standard_args` treats it as unsuitable for *any* version request. Note the
  header value is the argon2 **hash-format** version (0x13 = format v1.3) and says nothing about
  which release is installed — decoding it through the packed-hex major/minor/patch arithmetic
  yields `0.0.19`, a triple that corresponds to nothing. The module now takes the real library
  version from **pkg-config** (`libargon2.pc` → e.g. `20190702`), which is the only place it
  exists, and exposes the format version separately as `ARGON2_FORMAT_VERSION`. pkg-config also
  supplies `HINTS`, so a sandboxed package build binds the argon2 it actually declared instead of
  whatever sits in `/opt/homebrew`; the hard-coded `PATHS` remain as a last resort for hosts
  without pkg-config, where the release version is honestly reported as unknown rather than
  guessed. `FindNgtcp2.cmake` and `FindNghttp3.cmake` already resolved this way — this module was
  the holdout.
- **`scripts/check-abi-fingerprint.sh` failed on Linux + GCC, on a defect that does not exist.**
  The `exceptions` axis cannot be flipped under g++, which rejects `throw` under `-fno-exceptions`
  even in code it will not instantiate, so the mismatch build dies in `vendor/qev/ev++.h` *before
  the link the check is about*; clang accepts the unreached `throw` and proceeds. That shape landed
  in the "failed, but not with the symbol" arm and reported FAIL, so the whole script exited 1 and
  the `linux-gcc` lane was red. It is now an explicit SKIP with the reason named — which is what
  this script's own contract already promised — and the axis remains required and armed: a
  `-fno-exceptions` consumer that does not reach `ev++.h` compiles fine and then depends on the
  link symbol. Measured: 8 PASS on clang, 7 PASS + 1 SKIP on g++-14.
- **Standalone qb with default options could not configure on a host without a system zlib.**
  Standalone defaults `QB_INSTALL=ON` and `QB_DEPS_FETCH_FALLBACK=ON`, so zlib was built from
  source — and a source-built `zlibstatic` belongs to no export set, so `install(EXPORT qbTargets)`
  aborted at generate time with `target "zlibstatic" that is not in any export set`, naming neither
  zlib, nor qb, nor a way out. That is the documented `cmake --install` → `find_package(qb)` route
  failing on a bare machine. The condition is now detected where it happens and reported with the
  three ways out (install a system zlib, `-DQB_WITH_COMPRESSION=OFF`, or `-DQB_DEPS_FETCH_FALLBACK=OFF`).
- **`QB_MODULE_LIBRARIES` never reached the caller.** `qb_register_module()` wrote it with
  `PARENT_SCOPE`, but `qb_load_modules()` calls `add_subdirectory()` from *inside a function*, so
  the write landed in that function's frame and evaporated on return: with all three qbm modules
  loaded, the configuration summary still printed `Available libraries: qb-io;qb-core`. It now
  accumulates in a `GLOBAL` property and `qb_load_modules()` hands the list back and reports it —
  `Registered modules: qbm-http;qbm-pgsql;qbm-redis`.

- **`io/async/tcp/connector.h` ran three `#include` directives inside `namespace
  qb::io::async::tcp`.** `<coroutine>`, `<optional>` and `<chrono>` sat at `:640-642`, under
  `#ifdef __cpp_impl_coroutine`, between the braces of the namespace opened at `:69` — measured
  brace depth 1. An `#include` is a textual splice, so those directives declared
  `qb::io::async::tcp::std`, not `::std`. They were harmless only because an earlier header had
  already pulled the same three in, so each include guard fired and the misplaced directive was a
  no-op: an ordering accident, not a guarantee. Compiler-confirmed latent rather than live in both
  states — `qb::io::async::tcp::std::coroutine_handle<>` is rejected (`no member named 'std' in
  namespace 'qb::io::async::tcp'`, with clang's note pointing at the *global* `std` that
  `<unordered_set>` had already opened) while `::std::coroutine_handle<>` compiles. This is the same
  defect qbm-pgsql's `transaction_coro.inl` carried, where deleting the sibling `<fstream>` was
  measured to reparse it inside the namespace and emit 20 errors led by *did you mean
  `::std::basic_streambuf`?* — the `.tpp`/`.inl` elimination fixed that one as a side effect and
  left this one, which is the argument for a check rather than a merge.

  The three move to the top include block outside the namespace, `<coroutine>` keeping its
  `#ifdef` guard. Confirmed free: the preprocessed token stream is **identical** (351 693 tokens
  before and after), and every one of the 22 differing tokens is a bare integer — `__LINE__`
  expansions moving with the file, zero non-numeric differences. The instrument was controlled
  first by deleting `<chrono>` from the top block (299 260 token lines changed) and restoring
  byte-exact.

  `scripts/check-namespace-scoped-includes.py` now enforces this across qb, all three qbm modules
  and `examples/` (942 files, 6 832 directives), with `extern "C"` blocks and global-scope class-body
  X-macro splices deliberately allowed, vendored trees deliberately out of scope, per-surface
  anti-vacuous floors, and a brace-depth confidence check. It runs in `format-check.yml` and in the
  superproject's `dev/agent/verify.sh`, with negative controls that replant both real defects.

- **`script/qb-new-module.sh` cloned a repository that does not exist, and then destroyed the
  user's working directory.** Two defects, one of which is the reason the other went unnoticed.
  The clone URL was `isndev/qbm-sample` (`gh repo view` → *Could not resolve to a Repository*) while
  the `cd` two lines later named `qb-sample-module`, which is the repository that actually exists —
  a typo that survived because the two were separate string literals. And neither scaffolding script
  had `set -e`: with the clone failed, the `cd` failed, `cd ../${NAME}` failed, and `mkdir .git;
  mv * .git` then ran against the **invocation** directory, moving everything the user had there
  into a `.git` folder — exiting **0**, so a caller saw success. Reproduced end to end before the
  fix, and re-run after it: the directory and its contents survive, and the script stops at the
  failed clone. Both scripts now `set -euo pipefail`, derive the clone / `cd` / cleanup paths from a
  single `TEMPLATE` variable so they cannot drift apart again, refuse to run when the target or the
  template directory already exists, and exit non-zero (2) when the name argument is missing instead
  of `0`. This matters most for `qb-new-project.sh`, which `README.md` documents as
  `curl … | bash /dev/stdin MyProject` — i.e. it runs in whatever directory the user is standing in,
  and it took the identical path any time its own clone failed.

  **A second round found three more defects of the same shape — exit 0, wrong result — that
  `set -e` structurally cannot catch, because no command in them fails.** (1) `git --bare init`
  takes HEAD from the user's `init.defaultBranch`, while the push named `master` because that is the
  template's branch. On a machine configured with `init.defaultBranch=main`, HEAD pointed at a
  branch that did not exist, `git reset --hard` succeeded against an unborn HEAD without writing a
  file, `git submodule update` found no `.gitmodules`, and the script printed `Created 'MyProject'`
  and exited **0** over a directory containing nothing but `.git`. Reproduced under both settings.
  (2) `rm -rf "../${TEMPLATE}"` ran from inside `${NAME}`, so its target depended on where `${NAME}`
  had put us: a name containing a separator (`../foo`) moved the deletion one directory up onto an
  unrelated `qb-sample-project`. (3) Nothing removed the half-built directories when a later step
  failed, so the freshly added guards then refused the retry the user obviously wanted.

  Both scripts now validate the name as a plain directory name, resolve the single target path once
  and absolutely, and `trap` a cleanup that removes only what they created and only on failure. The
  bare-repo dance is gone with them: `git clone` into the target followed by `git remote remove
  origin` reaches the same result — full template history, no upstream remote — in two commands that
  cannot run anywhere else, take HEAD from the source rather than from `init.defaultBranch`, and
  create nothing outside the target, so there is no intermediate template directory to collide with.
  `mkdir .git; mv * .git`, the primitive that did the original damage, no longer appears in either
  file. Each script then **asserts** the result is non-empty and prints the file count instead of an
  unconditional `Created`, which is what turns this whole class loud; the assertion was positively
  controlled against a template whose only commit is empty. An intermediate `git init` + `git fetch
  +refs/heads/X:refs/heads/X` form was rejected on measurement: `fetch` refuses to write the branch
  HEAD is on, so it inverted defect 1 rather than fixing it, failing whenever `init.defaultBranch`
  happened to *match* the template's branch. Both scripts also take `QB_TEMPLATE_REF` to pin the
  template clone.

- **The two scaffolding templates are two major versions behind the framework, and every
  documentation surface describing them said otherwise.** Measured, not inferred:
  `qb-sample-project` pins qb at a commit from before **v2.0.0** and is internally consistent with
  it, so it configures *and builds* — which is why nothing ever complained. Repointed at qb `main`
  (v2.6.0) or `develop` (3.0.0) it fails to compile, first on `#include <http/http.h>` (3.0 spells
  it `<qbm/http/http.h>`), then on `bool onInit()` where the base has returned
  `qb::io::async::task<bool>` since before 2.6.0, then on `router().get()`, `qb::http::date::now()`
  and a `qb::json` initializer; configured the way its own README instructs
  (`-DQB_BUILD_TEST=ON` — the option has been `QB_BUILD_TESTS` for some time) it does not even
  configure, because `test/CMakeLists.txt` calls a `cxx_gtest()` that no longer exists.
  `qb-sample-module` has not been touched since **2019** and fails at line 3 of its own
  `CMakeLists.txt`: `qb_register_module()` reports `SOURCES is required for non-header-only
  modules`, and adding `HEADER_ONLY` only advances it to the next failure, which is that 3.0 expects
  a module's public headers under `src/qbm/<name>/` rather than in a flat `actor/ event/ service/`
  tree. `README.md` called the first "buildable" and the second "the layout `qb_load_modules`
  expects, with the `qb_register_module` call already wired"; `readme/6_guides/getting_started.md`
  called the result "a buildable CMake project with qb wired in and ready to extend". All three
  claims are now replaced by what was measured, with a pointer to the embed-in-an-existing-project
  path and, for modules, to the three real modules and their `.github/ci/superbuild/CMakeLists.txt`.
  Nothing builds either template in CI, in any repository, which is why none of this was caught.
- **The documented crypto surface described three functions that have never existed, and gave
  `ecies_encrypt`'s return pair in the wrong order.** `readme/3_qb_io/utilities.md` listed
  `ecdh_derive_secret` under *Key agreement* and `envelope_encrypt`/`envelope_decrypt` under
  *Hybrid encryption*; none is declared in `crypto.h` in any version, so a caller got a compile
  error against documentation. (`EnvelopeFormat` is real, and is consumed by nothing — which is how
  the invention looked plausible.) The real key agreement is `x25519_key_exchange`; the AEAD-with-
  metadata pair is `encrypt_with_metadata`/`decrypt_with_metadata`, now documented with a citation
  and a worked example. Separately, `ecies_encrypt` returns `{ephemeral_public_key, ciphertext}`
  ([`crypto_asymmetric.cpp` L718](https://github.com/isndev/qb/blob/4cdcf36b777143124fc7fa539009a58dc302a2b7/src/qb/io/crypto_asymmetric.cpp#L718)) while `ecies_decrypt` takes the ciphertext **first**, so the pair is
  deliberately not in call order — the reference said the opposite, and following it throws
  `Failed to create public key from raw bytes` at run time. Found by compiling and running the
  documented snippet rather than by reading it; every corrected snippet on that page now round-trips
  against an installed prefix. No library code changed.
- **qb did not compile at `-std=c++23`.** `CoroutineScheduler::owned_current_` is a
  `static inline thread_local std::unique_ptr<CoroutineScheduler>` — a `unique_ptr` to the very
  class it is a member of, so it is instantiated while that class is incomplete. C++23 made
  `~unique_ptr` `constexpr` (P2273R3), which makes libc++ and libstdc++ instantiate its body
  eagerly and reach `default_delete`'s `static_assert(sizeof(_Tp) >= 0)`:
  `invalid application of 'sizeof' to an incomplete type`. **45 of the 134** public headers stopped
  compiling on their own — `qb/main.h`, `qb/actor.h`, `qb/io/async.h` and every coroutine header —
  on AppleClang 21/libc++, clang++-19/libstdc++ and clang++-21/libstdc++, while g++-14 and every
  compiler at `-std=c++20` stayed green. A deleter declared before the class and defined after it
  (`qb::io::async::detail::scheduler_deleter`) removes the eager instantiation; every symbol,
  including the weak-external TLS descriptor `QB_ABI_ANCHOR` exists to preserve, is byte-identical
  to before. The `dev-cxx23` preset is now part of the release gate, which is what makes this
  class of defect visible at all: `release` and `feature-gates` are both C++20.
- **`register_type_id` published a stack address into the process-wide type-id registry.** The
  3.0.0 regression test for the registry passed a `type_id_slot` with **automatic** storage, and
  `register_type_id` links `&slot` into a list that outlives the call, so every later registration
  walked a dangling node. It passed only because that test ran last in declaration order:
  `--gtest_shuffle` gave `rc=139` (SIGSEGV) on 3 of 6 seeds. ASan was silent, because the reader
  is in the un-instrumented archive. Fixed in the test, and the contract is now **checked** rather
  than only documented — in Debug on POSIX, `register_type_id` asserts that `&slot` is outside the
  calling thread's stack before publishing it, with a death test and a matching negative control
  pinning that the check fires.

- **The event-id space forked under `-fvisibility=hidden`, and two distinct types received the same
  id.** `qb/core/Event.h` already documented that a type-id collision "silently breaks event routing
  (two distinct types collapse to the same slot in `router::memh`)"; this is that outcome, reachable
  without qb doing anything wrong. Measured on a host + `dlopen`ed plugin, plugin compiled
  `-fvisibility=hidden`: the host held `KillEvent=1, SignalEvent=2` while the plugin drew
  `KillEvent=1, Noop=2`. Both runs exited 0 with no diagnostic. Two things were needed. `QB_ABI_ANCHOR`
  restores coalescing for `_type_id_counter`, a namespace-scope `inline` variable — but **not** for
  the per-type magic static inside `type_id_for<T>()`: a block-scope static cannot be annotated back
  into the export trie, and measured, the hidden plugin exports **0** of the 8 magic statics its
  default-visibility twin exports while `__attribute__((visibility("default")))` on the variable *or*
  the function is accepted without a warning and changes nothing. So the magic static stopped being
  the identity: it now caches an id owned by `_type_id_registry`, a shared list keyed by
  `typeid(T).name()`. After the fix the hidden plugin reports `KillEvent=1, Noop=7` — identical to
  the default-visibility control. This also covers the case no annotation can reach: two separate
  copies of `libqb-core.a`, each with its own `Event.cpp` name table.


- **A gcc-built consumer linked against a clang-built qb corrupted the heap on the first empty
  `qb::unordered_map` it destroyed.** `free(): invalid pointer`, SIGABRT, no link-time diagnostic.
  When the key or value carries libstdc++'s cxx11 ABI tag (any `std::string`), clang appends
  `B5cxx11` to the mangled name of a function-**local static** and gcc does not, so ska's empty-table
  sentinel — `sherwood_v10_entry::empty_pointer()`, plus `sherwood_v3_entry::empty_default_table()`
  behind `qb::unordered_flat_map` — did not merge across the two objects. Every empty table points at
  that sentinel and `deallocate_data()` decides whether to free by comparing against it, so a table
  created on one side of the boundary and destroyed on the other took the free branch and handed the
  allocator static storage. Both sentinels now keep the tagged type out of the static: the v10 one is
  an `inline static` data member (mangled from the class template's arguments, which both compilers
  spell identically, and still constant-initialized), the v3 one keeps its function-local static but
  gets tag-free storage — raw bytes plus placement new — because hoisting *it* would have cost
  constant initialization and traded a cross-compiler bug for a static-initialization-order one.
  **macOS/libc++ has no cxx11 tag and is structurally blind to this**, which is why it survived; the
  new `ubuntu-abi-sentinel-sweep` CI job below is the only check that can see the class.
- **`send_n()` / `recv_n()` re-introduced the SIGPIPE that `send()` guards against.** They declared
  `flags = 0` while `send()`, `recv()`, `sendto()` and `recvfrom()` all default it to `MSG_NOSIGNAL`,
  and `send_n` forwards its flags straight into `socket::send()` — so the wrapper's `0` *overrode* the
  primitive's own default. A single write to a peer that had closed raised `SIGPIPE`, whose default
  disposition terminates the process. Not Linux-only, contrary to the folklore: current Darwin defines
  and honours `MSG_NOSIGNAL` (`0x80000`) too. It read as benign because `io/tcp/ssl/init.cpp` installs
  a process-wide `signal(SIGPIPE, SIG_IGN)` — with `QB_WITH_SSL=OFF` nothing catches it, so the new
  cases reset `SIGPIPE` to `SIG_DFL` in a forked child rather than trusting that initialiser.
  The same shape was then found in the descriptor **acquisition** paths: `open()` and `accept_n()` set
  the BSD/macOS socket-level `SO_NOSIGPIPE` backstop, but `socket(socket_type)` and
  `operator=(socket_type)` — how `socket::accept()` and `tcp::listener::accept()` produce their socket
  — did not. The three `setsockopt` sites are now one `suppress_sigpipe()` helper, so a new
  descriptor-producing path cannot silently skip it. The two guards are not interchangeable and both
  are needed: `setsockopt(SO_NOSIGPIPE)` on a socket whose peer has already closed fails with
  `EINVAL`, so the backstop alone does not rescue `send_n`.
- **The vendored `qev` fork kept upstream libev's include guards, so a consumer could not use both.**
  `ev.h` still said `EV_H_`, `ev++.h` `EVPP_H__`, the libevent-compat `event.h` `EVENT_H_`. `ev.h`
  is installed and `<qb/main.h>` pulls it in transitively (`core/Actor.h` → `io/async/coroutine.h` →
  `coroutine/scheduler.h` → `ev++.h`), so any binary that also used a real libev broke in **both**
  include orders — with qb first `ev_default_loop` is undeclared, with libev first the errors land
  inside qb's own `ev++.h` — and there was no workaround short of splitting the two APIs across
  different `.cpp` files. Every guard is now named after the fork: `QEV_H_`, `QEVPP_H_`,
  `QEV_EVENT_H_`, `QEV_EVENT_COMPAT_H_`, `QEV_WRAP_H`, `QEV_WEPOLL_H_`, `QEV_CONFIG_H_`. No
  conditional anywhere reads any of those names, so the rename is inert beyond the guards. The
  path-redirect macros `EV_H`, `EV_EVENT_H` and `EV_CONFIG_H` — no trailing underscore, set by CMake
  as `PUBLIC` compile definitions — are deliberately untouched. This completes the `ev_*` → `ev_*`
  rename recorded under *Changed*: the C symbols moved first, the header-level coexistence was left
  unfinished. The 24 `event_*` libevent-compat symbols still collide at link time, still deliberately.
- The documented return convention for the TLS `connect*` / `n_connect*` family said a failed peer
  verification "surfaces as `qb::io::SocketStatus::CertificateError` (value 1)". It does not, and
  never did: verification failure fails the handshake inside `handCheck()`, which disconnects and
  returns `-1`, indistinguishable at this level from any other handshake error. `CertificateError` is
  declared in the enum and returned by nothing in the tree. The enumerator stays (it is public
  surface); `readme/3_qb_io/ssl_transport.md` now states what actually happens and points at
  `SSL_get_verify_result()` for callers who need to tell the cases apart.
- Three shipped `#include` directives named files that do not exist, on every platform:
  `<qb/io/async/epoll.h>` (an **installed public header**) included `"../helper.h"`, deleted in
  `09b1d3c2` -- the header has been uncompilable ever since, and because the missing include was
  also the only thing defining `__WIN__SYSTEM__`, its `#error "epoll is not available on windows"`
  guard could never fire. `qb/io/system/sys__socket.h` included `"qb/socket.cpp"` under
  `QB_HEADER_ONLY`; the implementation has always been the sibling `sys__socket.cpp`, so
  `-DQB_HEADER_ONLY` failed outright. The vendored `ev.c` carries upstream libev's dangling
  `#include "ev_iocp.c"` (renamed `ev_iocp.c`): upstream never shipped that file and neither does
  qev, and `EV_USE_IOCP` is reachable from no qb configuration, so the branch now says so with an
  `#error` instead of reporting a missing file.
- `<qb/uuid.h>` included `<qb/vendor/uuid/include/uuid.h>` *above* its own `QB_UUID_H` include guard,
  leaving the vendored include outside the guard it was meant to sit behind.
- **`<qb/main.h>` alone could not link `qb::Actor::push<E>` / `qb::Pipe::push<E>`.** `Main`'s own
  bodies reach a complete `qb::Actor` with every member template *declared*, while Actor's bodies were
  reached only by `qb/actor.h`, `qb/patterns.h` and `qb/core/patterns.h`. A TU whose only qb include
  was the engine umbrella compiled clean and failed at link. `qb/main.h` now pulls
  `core/VirtualCore.h`, the same position and for the same reason as [`qb/actor.h` L18](https://github.com/isndev/qb/blob/4cdcf36b777143124fc7fa539009a58dc302a2b7/src/qb/actor.h#L18).
  `<qb/core/Actor.h>` alone still does **not** carry the template bodies, and that stays deliberate:
  they need a complete `qb::VirtualCore`, and `VirtualCore.h` is what drags `<windows.h>`,
  `WIN32_LEAN_AND_MEAN` and `NOMINMAX` into a TU. The umbrellas are the entry points; the class
  headers are not. (Stated in terms of the `.tpp` files through the release drafts; those are gone —
  see *Removed* — and the bodies now sit at the tail of `VirtualCore.h`.)
- **`<qb/io/async/coroutine/task.h>` alone could not destroy a `task<T>`.**
  `defer_frame_destruction` / `forget_frame_if_current` were declared here **without `inline`** and
  defined `inline` in `scheduler.h`: a formal ODR mismatch between TUs that see one declaration and
  TUs that see both, and it silenced the `-Wundefined-inline` that would have said so. Both are now
  `inline`, and task.h pulls `scheduler.h` from its **tail** — after `task<T>` is complete, inside the
  guard, which is the one position that works in both include orders. `inline` alone was necessary but
  **not** sufficient: an inline function must be *defined* in every TU that uses it. `~task<T>` is
  called by every consumer that owns a task, and `generator.h` hit the same wall.
- **18 installed headers were not self-contained** — each compiled only because something else came
  first, and each now carries the one include it needs, named in a comment:
  `coroutine/cancellation.h` (`combinators.h` — `when_any` / `timeout_error`),
  `coroutine/channel.h` (`<any>`), `coroutine/generator.h` (`task.h`, `<vector>`, `<memory>`),
  `coroutine/shared_task.h` (`utils.h` — `coro_scheduler()`), `coroutine/scope.h` and
  `coroutine/stream.h` (`sync.h` — `semaphore`), `coroutine/sync.h` and `async/tcp/server.h`
  (transitively), `async/io_handler.h` (`<qb/utility/type_traits.h>` — `qb::has_on`),
  `system/container/ring_buffer.h` (`<cstddef>`, `<iterator>`), and
  `core/patterns/{discovery,supervisor}.h` (`VirtualCore.h`, which carries Actor's template bodies —
  both instantiate `push<E>` / `push_to<E>` in a non-dependent context).
  `ring_buffer.h` and `generator.h` are **libstdc++-only**: libc++ supplies `ptrdiff_t` and
  `std::shared_ptr` transitively and libstdc++ does not, so no amount of macOS testing could have
  found them. Both came out of the Linux leg.

## [2.6.0] - 2026-08-02

### Added

- **Asynchronous actor initialization.** `Actor::onInit()` is now a coroutine
  (`qb::io::async::task<bool>`): an actor may `co_await` during init (sleep, `qb::ask` a peer, run a
  pattern). While a suspended `onInit()` is in flight the actor is **Activating** — inbound unicast
  business events are stashed and replayed FIFO once it becomes active (broadcasts and `KillEvent`
  still pass through), bounded by a configurable `qb::VirtualCore::activation_deadline_ns` (default
  5 s) that makes mutual-init deadlocks impossible. `~Actor()` is deferred while an init frame is in
  flight, so `this` is safe across a `co_await` in `onInit()`.
- **Phase-aware `ActorHandle<T>`.** `addRefActor<T>()` now returns `qb::ActorHandle<T>` (alias
  `RefActorHandle<T>`) with `id()` (valid immediately), `ready()`, `co_await ready_async(ctx)`, and a
  phase-aware `get()` that resolves the live actor only once active and never dangles. New
  `Actor::is_active()` (alive **and** activated) complements `is_alive()`.
- **Native request/response `ask`.** `qb::ask(ctx, target, event, timeout)` with `qb::AskEvent` /
  `qb::Request<Resp>`, `qb::answer(...)`, and `Actor::resolve_ask(e)`; a custom single-timer awaiter
  (response / timeout / scope-cancel) with no lingering helper tasks.
- **Patterns library** (`qb/patterns.h`, header-only free functions over the kernel): request,
  scatter (`ask_all` / `ask_any`), saga (`run_saga` + reverse-order compensation), resilience
  (`ask_retry`, `ask_guarded`, `CircuitBreaker`, `retry_policy`, `circuit_open_error`), routing
  (`WorkerPool`), pub/sub (`PubSub<Topic>`), supervision (`Supervisor`).
- **Actor-scoped coroutines.** `Actor::spawn()` (cancelled on kill via a per-actor cancellation
  scope) alongside `spawn_detached()` (renamed from `spawn_async`, runs to completion orphaned);
  `Actor::context()` exposes a cancellation-aware `ScopedCoroContext`.
- `qb::io::async::cancellation_token::remove_on_cancel(id)` (and `on_cancel` now returns a
  registration id) so cancellation-aware awaiters deregister on normal completion — a long-lived
  (actor-scope) token no longer accumulates callbacks across a `co_await ctx.sleep(...)` loop.
- `qb::LoopEvent` — per-loop-pass context (`now`, `iteration`) handed to the actor periodic tick,
  unifying the tick with the `on(Event&)` dispatch shape and keeping it forward-compatible.
- **Patterns enrichment.**
    - Quorum scatter: `qb::ask_quorum(ctx, targets, k, req, timeout)` resolves with the first **k** of
      N replies (the majority middle-ground between `ask_any` and `ask_all`); throws if the quorum
      becomes unreachable, and is cancel-on-kill.
    - Bounded scatter: `qb::ask_all(ctx, targets, req, timeout, max_in_flight)` caps in-flight asks
      via a true cancel-safe **sliding window** — fan out to many targets without overwhelming a
      downstream.
    - `qb::bulkhead` (failure isolation): bounds concurrent operations through a resource;
      `co_await bulkhead.enter(ctx)` returns an RAII slot, waiting cancellation-aware when full.
    - `qb::io::async::semaphore::acquire(cancellation_token)`: a **cancellation-aware** acquire — a
      kill while parked unwinds cleanly and retracts the queued claim (no permit leak), so the next
      waiter is served correctly. (Backs `bulkhead` and bounded `ask_all`.)
    - `qb::retry_policy::jitter` (in `[0, 1]`, default `0`): randomizes each `ask_retry` backoff over
      `[backoff*(1-jitter), backoff]` to desynchronize retry storms.
    - `qb::Supervisor`: killing the supervisor (a `KillEvent`) now tears down its children first (no
      orphans); and an optional `restart_window` turns `max_restarts` into a sliding-window intensity
      ("N restarts within T") instead of a lifetime-cumulative cap.
    - `qb::run_saga` compensation is cancellation-aware: a kill mid-rollback aborts the remaining
      compensations instead of spinning through them.
    - `qb::rate_limiter` (alias `qb::token_bucket`): a cancellation-aware token-bucket throttle
      (`acquire(ctx)` / `try_acquire(now)`) completing the resilience trio with `CircuitBreaker` and
      `ask_retry`.
    - Deadline budget: `qb::deadline` + `qb::deadline_in(ctx, dur)` / `qb::remaining(dl, ctx)` /
      `qb::ask_by(ctx, target, req, deadline)` — thread one absolute deadline through an ask chain to
      bound its *total* latency end-to-end (fails fast once the budget is spent).
    - **Coroutine discovery & liveness.** `co_await qb::ping(ctx, target, timeout)` → `bool` (targeted
      liveness) and `co_await qb::require<T>(ctx, timeout)` → `std::vector<ActorId>` (typed discovery
      within a window), with `qb::resolve_require(e)` for the asker's `on(RequireEvent&)`. An awaitable
      replacement for the legacy `Actor::require<...>()` + `on(RequireEvent&)` + `is<T>()` dance (which
      still works). `qb::PingEvent`/`qb::RequireEvent` now carry an echoed `correlation_id` (0 = legacy
      path), and `PingEvent` type `0` is a wildcard liveness probe.
    - `qb::CoroContext::broadcast<E>(args)` — broadcast from inside a spawned coroutine (mirrors
      `Actor::broadcast`; backs `qb::require`).
- **`onInit()` is a first-class coroutine context for the WHOLE pattern library.** A unified
  *continuation registry* + a generalized activation gate now deliver **every** correlated coroutine
  reply (`ask`, `ask_stream`, `ping`, `require`) to an actor that is still *Activating* — not just
  `ask`. So `co_await qb::ask_stream(...)` and `co_await qb::require<T>(...)` work **inside
  `onInit()`** (e.g. *discover-before-activate*: block activation until peers/streams resolve),
  bounded by `activation_deadline_ns`. New `qb::CorrelatedEvent` base (carries `correlation_id`)
  unifies the routing; `AskEvent`/`RequireEvent` derive it.
- `qb::Actor::now()` — the typed `qb::wall_time` view of `time()` (cached per loop iteration); plus
  `qb::wall_from_unix_nanos(ns)`.
    - Idempotency: `qb::answer_idempotent(self, e, cache, fn)` + `qb::dedup_map` (bounded LRU) +
      `qb::idempotent_event` — a responder runs the effect **once per stable `idempotency_key`** and
      replays the cached response for retries/duplicates.
    - Aggregation: `qb::batcher<T>` coalesces items and flushes on a **count** or **time** window
      (whichever first); the window timer is scope-bound (a kill cancels it, no `on_flush` on a dead
      actor).
    - Streaming: `qb::ask_stream` returns a `qb::stream<E>` of many replies for one request
      (`qb::StreamRequest<Chunk>`, responder helpers `qb::yield_answer` / `qb::end_stream`; the asker
      routes chunks with `resolve_ask` — they are `AskEvent`s); per-chunk timeout, cancel-on-kill, and
      a loud `stream_overflow_error` rather than silently dropping chunks.
- **Self-locating resources** (`qb/io/system/file.h`, namespace `qb::io::sys`):
  `self_path()` (absolute path of the running executable, via `GetModuleFileNameW` /
  `/proc/self/exe` / `_NSGetExecutablePath` — independent of `argv[0]` and the cwd), `self_dir()`
  (its parent directory), and `resolve_resource(std::filesystem::path)` — resolves a relative
  resource path against the cwd first (historical behaviour), then the executable's own directory,
  so a binary shipped next to its assets finds them from **any** working directory. Absolute paths
  pass through unchanged.

### Changed

- `Actor::onInit()` signature: `bool onInit()` → `qb::io::async::task<bool> onInit()` (`co_return
  true/false`). A synchronous init simply `co_return`s and pays none of the suspended-init
  machinery. **Source-incompatible** — see the migration guide.
- `qb::ICallback` periodic hook: `void onCallback()` → `void on(qb::LoopEvent const&)`. The tick is
  now an `on(...)` handler like every other notification (carrying `qb::LoopEvent`); register/
  unregister via `registerCallback`/`unregisterCallback` as before. **Source-incompatible.**
- `addRefActor<T>()` / `addRefHandle<T>()` return `ActorHandle<T>` instead of a raw `T*`.
- Discovery: `qb::RequireEvent` is auto-registered with a default handler (like `KillEvent`/
  `PingEvent`) that routes coroutine `ping`/`require` replies — **no `on(RequireEvent&)` boilerplate**.
  Removed `qb::RequireEvent::status` and the `qb::ActorStatus` enum (a reply *is* the liveness signal;
  `Dead` was never sent). The free `qb::resolve_stream` / `qb::resolve_require` are gone: stream
  chunks are routed by `Actor::resolve_ask` (they are `AskEvent`s) and discovery replies by the
  default `Actor::on(RequireEvent&)` / `Actor::resolve_require`. **Source-incompatible** for code that
  read `RequireEvent::status` or called the removed free functions.
- **Filesystem-path APIs now take `std::filesystem::path`** (were `std::string` / `const char*`), so
  Unicode paths are handled natively (Windows opens via `CreateFileW`): `sys::file::open` + the
  `file` ctor + `file_to_pipe` / `pipe_to_file::open`; the SSL helpers `create_server_context`,
  `load_ca_certificates` / `load_ca_directory`, `configure_mtls_server_context`,
  `configure_client_certificate`, `configure_dh_parameters_server` (and the `ssl::listener` mirrors);
  the UNIX-domain-socket `connect_un` / `n_connect_un` / `listen_un` / `bind_un` (tcp + udp + ssl);
  `async::file_watcher` / `directory_watcher::start`; and `nanolog::initialize`. URL/URI/route paths
  and remote/wire paths stay `std::string`. **Source-compatible** for callers — `std::string`,
  `const char*`, and string literals implicitly convert to `std::filesystem::path` — but an **ABI
  break** (the mangled symbols change), so rebuild dependents.
- SSL cert/key/CA/DH file paths are resolved through `qb::io::sys::resolve_resource` consistently
  across `create_server_context` and the CA/DH/client-certificate helpers, so a relative path works
  from any working directory (absolute paths unchanged).

### Fixed

- `qb::io::inet::endpoint::to_string()` for IPv6 wrote the closing `]` one byte early, **truncating
  the last character of every IPv6 address** (e.g. `::1` rendered as `[::]`, `2001:db8::abcd` as
  `[2001:db8::abc…]`). The bracket offset now accounts for the leading `[`.
- Coroutine frame pool aligns to the canonical cache line (`QB_LOCKFREE_CACHELINE_BYTES`) so a
  by-value `qb::Event` in a frame no longer faults under `-O3 -march=native`.
- Activation-stash events with non-trivial payloads are destroyed (not leaked) when an async
  `onInit()` fails, the actor is killed during init, the deadline expires, or the stash cap overflows.
- Windows server bind correctness/security: `socket::pserve` now sets `SO_EXCLUSIVEADDRUSE` on
  Windows instead of `SO_REUSEADDR`. The old `SO_REUSEADDR` had *hijack/shadow* semantics there — a
  bind to an in-use port succeeded but was silently shadowed by the existing socket, so the listener
  never accepted. An in-use bind now fails fast with `WSAEADDRINUSE` and no other process can hijack
  the port. POSIX keeps `SO_REUSEADDR` for fast `TIME_WAIT` rebind (guarded by `#ifdef _WIN32`).
- File/directory watcher path lifetime: libev `ev_stat` stores the path *pointer* without copying,
  so `async::file_watcher` / `directory_watcher` now own the path string for the watcher's lifetime
  (no dangling watch path).

## [2.0.0]

The 2.0 series modernizes the framework's vocabulary and hardens the runtime. Highlights below; the change
is broad, so entries are grouped rather than exhaustive.

### Added

- C++20 baseline across the framework (`QB_CXX_STANDARD=20` by default, `QB_CXX_STANDARD=23`
  supported, extensions off).
- A canonical `std::chrono` time vocabulary: `qb::duration` (nanosecond span), `qb::mono_time`
  (steady-clock instants), and `qb::wall_time` (system-clock instants), with helpers in
  `qb/include/qb/system/time.h`.
- QUIC/HTTP3 transport with tri-state `QB_WITH_QUIC` auto-detection (enabled when ngtcp2 is present).
- Tree-wide position-independent code and a modernized CMake configuration (presets, install/export,
  dependency resolution with system-first fallback).

### Changed

- **Time handling migrated to the new chrono model.** All timeout, delay, interval, latency, and deadline
  APIs now take `qb::duration` or a clock-typed instant. The previous `qb::Timestamp` / `qb::Duration`
  types are removed (see *Removed*).
- CMake build modernized: corrected PIC handling, dependency lookup, and install/export of `qb::core` /
  `qb::io` targets.
- Warning hygiene: builds clean under `-Wall -Wextra -Wpedantic`.

### Removed

- `qb::Timestamp`, `qb::Duration`, and `qb::TimePoint`. Replace `qb::Duration` with `qb::duration`, and
  `qb::Timestamp` / `qb::TimePoint` with `qb::mono_time` or `qb::wall_time` depending on use (a monotonic
  anchor vs. a calendar instant). See the [migration guide](./readme/6_guides/migration_guide.md).

### Fixed

- qb-io async/transport: use-after-free on protocol switch; stop the I/O watcher before the transport file
  descriptor closes in client/server/acceptor destructors.
- qb-io coroutine: spawned-frame leak and channel use-after-free (parked waiter resumed after destruction).
- qb-io crypto: implemented missing key generation and corrected Argon2 password hashing.
- qb-io URI: out-of-range ports are rejected instead of silently truncated.
- qb-system: lock-free SPSC/MPSC memory-safety and correctness fixes; ring-buffer copy exception safety;
  ISO 8601 parsing treated as UTC.
- qb-core: actor lifecycle, event routing, and core-affinity hardening from a deep audit.

### Security

- QUIC: connection-limit denial-of-service mitigation, fail-closed RNG, and flow-control hardening.
- async/transport and crypto paths hardened to fail closed under malformed or hostile input.

[Unreleased]: https://github.com/isndev/qb/compare/v3.3.0...HEAD
[3.3.0]: https://github.com/isndev/qb/compare/v3.2.1...v3.3.0
[3.2.1]: https://github.com/isndev/qb/compare/v3.2.0...v3.2.1
[3.2.0]: https://github.com/isndev/qb/compare/v3.1.0...v3.2.0
[3.1.0]: https://github.com/isndev/qb/compare/v3.0.1...v3.1.0
[3.0.1]: https://github.com/isndev/qb/compare/v3.0.0...v3.0.1
[3.0.0]: https://github.com/isndev/qb/compare/v2.6.0...v3.0.0
[2.6.0]: https://github.com/isndev/qb/releases/tag/v2.6.0
