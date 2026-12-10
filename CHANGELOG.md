# Changelog

All notable changes to qb are documented here. The format is based on
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project adheres to
[Semantic Versioning](https://semver.org/). See [VERSIONING.md](./VERSIONING.md) for the compatibility
policy.

## [Unreleased]

### Added

- **`timer_awaiter::wake()`: the owner of a `sleep()` ends it before its time (Huly QB-1283).** The awaiter that
  `qb::io::async::sleep()` returns can be kept by what awaits it -- a local of the coroutine, a member of an awaiter of
  its own -- and ended early from there: `wake()` stops the timer, then wakes the coroutine once, from the scheduler's
  next drain as when the timer fires, never inline. Called after the timer fired, a second time, or on a `sleep(0)` --
  a yield, not a timer, which yields when it is awaited, woken or not --, it does nothing; called before the coroutine
  suspends, a timed sleep does not suspend; the frame may be destroyed after it, and its destruction takes back what
  was queued. On the thread that awaits only: a call from another thread is a data race on its loop and its scheduler,
  forbidden and not checked. Until now the only way was `awaiter_base::on_event_ready()`, libev's own
  entry, which leaves the timer armed: a timer that falls before the frame runs wakes it a second time, which one
  scheduler's queue refuses and a thread with two does not. `qb-io-test-unit-awaiter-protocol` holds it with six
  cases: a sleep woken by its owner before its timer (resumed once, at the next drain, the timer stopped), the timer and
  the wake in either order, a frame destroyed after the wake by `cancel_spawned()`, one destroyed with the task that
  held it while the coroutine that awaited that task is reclaimed (never resumed, no frame left, nothing left queued),
  a sleep woken before it is awaited (it does not suspend, no timer armed) and a woken `sleep(0)` (it still yields
  once). qbm-pgsql's run uses it for its back-off.
- **`protocol_pass()` on `qb::io::async::io`, `qb::io::async::input` and `qb::io::async::buffered_io`: a component
  that runs its protocol outside the read loop keeps it from being destroyed under its own member function (Huly
  QB-1278).** `clear_protocols()` retires the protocols when it is called from the read loop's dispatch, and destroys
  them before it returns anywhere else. But the read loop is not the only place a protocol's member function runs: a
  session calls its protocol from `on(event::pending_write&&)` or `on(event::eos&&)`, from a timer, from its own
  public interface, and such a function may reach application code -- an observer, a completion callback, a lifecycle
  hook -- and go on after it. A clear made there destroyed the protocol under that function. `[[nodiscard]] auto
  protocol_pass() noexcept` returns an object under which a clear retires instead, as under the dispatch; held
  across the call (`const auto pass = this->protocol_pass();`), it ends what was retired when it returns. Passes
  nest, with each other and with the read loop's dispatch, and the outermost of those on the stack ends the
  protocols: a pass opened by a handler leaves them to its read pass, and a read pass that ran under a pass -- its
  code ran the loop -- leaves them to that pass. They end as any retired protocol does, the dispatch flag raised;
  a destructor that resumes the reading there (`resume_reading()`) is not the handler that suspended it -- no read
  pass follows an ending --, so that resume asks the loop for what the suspension retained, as it does from anywhere
  else; and a dispatch the component refused there -- the destructor asked the loop for that slice, for the teardown
  of a `disconnect()`, for input the transport holds, then ran the loop itself -- is asked again once the ending is
  over. A pass does that one thing -- the component is still dispatched under it and its teardown is not held --,
  costs an increment and a decrement when nothing is cleared, and nothing on the read path: the object keeps its
  size. It is one call's scope, an automatic object of the function that runs the protocol: the type refuses a copy,
  a move and an unqualified `new`, it must not be placed in an object that outlives the call nor held across a
  coroutine's suspension, and a build with assertions stops when a component is destroyed under one. Nothing changes
  for code that opens none: a clear outside any pass destroys before it returns. The modules that run their protocol
  outside the read loop adopt it in their own entries.
- **`pause_reading()`, `resume_reading()` and `reading_paused()` on `qb::io::async::io` and `qb::io::async::input`: a
  component suspends and resumes its READING (Huly QB-1270).** A handler that cannot take the next message yet -- a
  request it must finish first, a consumer behind it that is full -- had `stop()`, which stops the watcher whole
  (nothing is written either) and does not end the read pass under way: the messages one read had brought kept
  coming. `void pause_reading() noexcept`, called from the handler of a message, makes that message the last of its
  read pass -- it is consumed whole and what follows stays in the input buffer --; called from anywhere else, no
  message is delivered from then on. Readability is no longer watched, so a peer that keeps sending fills the
  socket's buffer and is slowed down by its own transport; writing goes on. `void resume_reading() noexcept` watches
  readability again and hands what the suspension retained to the protocol FROM THE LOOP, in a dispatch it asks for,
  before anything is read again: never from inside the call, and a peer's end of stream is seen after it, once.
  `[[nodiscard]] bool reading_paused() const noexcept` says whether the reading is suspended. A suspension lasts
  until the resume or the end of the connection: `dispose()` clears it once `on(event::disconnected&&)` has returned,
  and so do `reset_io_state()` and `reset_for_reconnect()`, so a client that connects again reads. `start()` neither
  makes nor ends one -- a `pause_reading()` made in a session's constructor holds from the first start, and a
  `stop()` and a `start()` leave a suspension --; it only asks again for the slice a resume had asked for, when a
  `stop()` dropped that dispatch or the resume was made while stopped. `ready_to_read()` has no effect under a
  suspension. `close_after_deliver()` and its lingering close go through it, a close with nothing queued watching for
  its peer's end as a component that reads does; after a `disconnect()` what was retained is never delivered. A peer
  that closes is learned of at the next write or at the resume, not before: an inactivity timeout bounds that wait.
  Over TLS a handshake under way is read until it completes, a read that must write first is made again when its
  write leaves, and a read the loop is asked for all the same is still made; the application data such a read
  brings is retained up to the read cap, which ends the connection as it does for any read. Stream transports only:
  the calls do not compile on a datagram transport, whose every read is one datagram. An acceptor is an `input<>`
  whose read accepts a connection: a server that suspends its reading accepts nothing -- the connections wait in the
  listen backlog -- until it resumes. A component that never suspends pays one byte of state, tested with the
  disconnection reason in the branch the slicing loop already had, and one test at the head of the read branch.
- **`qb::io::tcp::ssl::socket::close_notify()`, `quiet_shutdown()` and `mark_cut()`: the TLS end of stream, sent or
  withheld (Huly QB-1270).** `bool close_notify() noexcept` writes this side's `close_notify` alert once and never
  waits for the peer's -- OpenSSL's fast shutdown; it answers whether the alert was handed to the socket, leaves the
  socket's blocking mode as it is (on a blocking socket the alert waits for room as a write does), and sends nothing
  before the handshake completed, after a fatal TLS error, after a socket error (a reset) `read()` or `write()` met,
  or while OpenSSL still holds a record it could not write whole; a peer whose own alert was read is answered.
  `void quiet_shutdown() noexcept` ends the session without the alert, now and from a later `disconnect()`: for a
  stream that is cut rather than ended. It sets no OpenSSL quiet-shutdown mode. `void mark_cut() noexcept` marks a
  stream that goes on and must not end as whole: reads and writes continue, and whoever ends it sends no alert.
  `disconnect()` sends the alert as the first does, on a socket it makes non-blocking; qb-io decides which of the
  three its own closes call.
- **`qb::io::tcp::ssl::socket::release_handle()` gives a TLS socket's descriptor away with its `SSL` object detached
  from it (Huly QB-1270).** `socket_type release_handle() noexcept` hides the one inherited from `tcp::socket`: the
  socket BIO is freed first (the descriptor stays open) and the connected state cleared, so nothing the socket still
  holds names a descriptor it no longer owns; a `read()` or a `write()` afterwards fails. qb-io calls it when the io
  object that owns the socket ends its own connection and the loop takes the descriptor (the defect it closes is
  under Fixed).
- **`qb::io::tcp::ssl::socket::read_wants_write()`, `write_wants_read()`, `rehandshaking()` and `handshaking()`: the
  direction a TLS read or write waits for when it is not its own, and a handshake under way (Huly QB-1270).**
  `[[nodiscard]] bool read_wants_write() const noexcept` is true after a `read()` that answered `-1` with a would-block
  because it must write first -- a handshake message answering what it read, a server's handshake flight -- and the
  socket could not take that write: read again when the socket can take a write. The next `read()` lowers it whatever
  it answers, data included, so it can be asked later as well: the io objects ask it to tell a read that waits to
  write from a component whose reading is suspended. `[[nodiscard]] bool write_wants_read() const noexcept` is true
  after a `write()` that answered `0` because OpenSSL waits for the peer's next handshake message: write again once a
  read has taken it. That one is meaningful right after that answer only, as `handshake_wants_write()` is after
  `handshake_status()` answered `0`: a write that succeeds does not lower it. Each is a flag the call left, read with
  no I/O and no OpenSSL call. `[[nodiscard]] bool rehandshaking() const noexcept` is true while a handshake is under
  way on a connection whose first one completed -- a TLS 1.2 renegotiation, a TLS 1.3 post-handshake message being
  taken or answered --: OpenSSL's `SSL_in_init()` once connected, no I/O. `[[nodiscard]] bool handshaking() const
  noexcept` is `SSL_in_init()` whether the first handshake completed or not: what the transport still has to read
  when its component's reading is suspended. OpenSSL takes the peer's application data during a handshake after the
  first from `SSL_read()` alone. The io objects watch what the four say (the defects they close are under Fixed); a
  socket driven by hand does the same.
- **A TCP session reads and sets its transport's write-buffer cap: `max_write_buffer_size()` and
  `set_max_write_buffer_size()` on `qb::io::async::tcp::client` (Huly QB-86).** The session -- what
  `qb::io::use<S>::tcp::client` and its TLS form build on, the server-associated and the standalone form alike --
  holds its transport as a private base and re-exposed `in()`, `out()` and `transport()` from it, not the two
  accessors of `qb::io::stream`. Neither the session nor a protocol over it could read the cap `publish()` enforces by
  disconnecting the peer (`disconnect_reason::buffer_overflow`, `QB_MAX_WRITE_BUFFER_SIZE` by default) or set another:
  qbm-http's HTTP/2 protocol bounded a streamed flush by qb-io's default instead, and a test that needed a small cap
  hid the getter in its derived session. Both are public now, as they are on the QUIC stream and the UDP transport; a
  member of the same name a derived session declares hides them, as before. A session that lowers the cap gets its
  `publish()` held to it at once -- below what is already queued, the next `publish()` disconnects. A transport given to
  `tcp::client` provides both names, as `qb::io::stream`, the base of every shipped transport, does.
- **A TCP session reads and sets its transport's read-buffer cap as well: `max_read_buffer_size()` and
  `set_max_read_buffer_size()` on `qb::io::async::tcp::client` (Huly QB-86).** The session re-exposed the write cap's
  two accessors and left the read cap's where they were, members of its private transport: a session could bound what
  it queues for a peer and not what a peer makes it buffer, and neither it nor a protocol over it could read the cap
  `read()` enforces (`QB_MAX_READ_BUFFER_SIZE`, 200 MB, by default) -- `set_max_read_buffer_size()` on a session did
  not compile. Both names are public now on the two forms of the session, the server-associated one and the
  standalone one, over TCP and over TLS alike (`use<S>::tcp::client`, `use<S>::tcp::ssl::client`), beside the write
  cap's. A cap set while the session is connected is the one its next read obeys: the session reads up to it, and
  once its input buffer holds that much with no message consumed, the next read is refused -- whether more octets
  or the peer's end of stream brings it -- and the session ends with `disconnect_reason::buffer_overflow`, not as
  closed by its peer (what a cap means for a read: under Fixed). A cap of 0 refuses every read. A member of the
  same name a derived session declares hides them, as for the write cap. A transport given to `tcp::client`
  provides both names, as `qb::io::stream`, the base of every shipped transport, does.
- **`qb::io::transport::stcp::held_input()`: the decrypted octets a TLS transport holds that no read has taken (Huly
  QB-86).** `std::size_t held_input() const noexcept` is OpenSSL's `SSL_pending()` for the transport's session, and 0
  without one. A TLS record is decrypted whole, so a `read()` with less room than the record leaves the rest inside
  the session, where no readiness of the socket announces it. `async::io` and `async::input` read it on their own
  (under Fixed); a component that drives `read()` itself calls it again, once its input buffer has room, while
  `held_input()` is not zero. Beside it, `bool last_read_filled() const noexcept` says whether the transport's last
  read of the socket filled the place it asked for -- the only read that can leave octets of its record behind --
  and the two bases test it before they ask `held_input()` after a read. A transport of your own that buffers below
  its descriptor declares `held_input()` and is read the same way, under one obligation: it counts only octets its
  next `read()` with room takes. A component is dispatched again only after a read that took octets, so held input
  that no read takes is asked for once -- by `start()` or `ready_to_read()` -- and never again. Such a transport may
  declare `last_read_filled()` as well; without it the bases ask after every read that took octets. The async base
  must be able to name what the transport declares: on a component composed by hand over a private transport, with
  no `friend` for its base, the member is taken for absent, silently, and nothing is read for it
  (`async::tcp::client` names its base a friend).
- **`qb::deadline_at(qb::mono_time)`: a `qb::deadline` built from an instant of the monotonic clock (Huly QB-1199).**
  The typed spelling of `deadline{...}`: `qb::deadline_at(qb::mono_now() + 2s)`, `qb::deadline_at(qb::mono_time::max())`
  for a deadline never met, an instant before the clock's epoch for one already past. Why `at_ns` is no longer a date:
  under Changed.
- **An installed qb built with QUIC gets a Linux consumer in CI, both senses of its OpenSSL-major comparison read on
  real ELF libraries (Huly QB-1219).** QB-1183 has an installed qb compare, at its consumer, the OpenSSL that
  libngtcp2_crypto_ossl links with the one the consumer links, read from the libraries' dependency lists, and warn on
  two majors -- they crash at the first QUIC handshake. That reading had run on macOS only (`otool -L`): every
  `install-consume` job installs qb without QUIC, Ubuntu 24.04's archive lacking libngtcp2's OpenSSL helper (it needs
  OpenSSL 3.5). The new `installed-quic-consumer` job builds and installs qb with QUIC required in an Ubuntu 26.04
  container, whose archive carries the helper, and the new `scripts/check-installed-quic-openssl.sh` consumes the
  prefix. It requires the system's libngtcp2 and OpenSSL on one major to give no warning, with the installed
  FindNgtcp2.cmake's readings not empty and equal to `readelf -d`'s own (a reader that read nothing would be silent
  too), through its `objdump -p` fallback as well (readelf made to fail), and the consumer to build, run, load
  libngtcp2_crypto_ossl and one libssl and one libcrypto major (`ldd`); and each of the four libraries alone on the
  next major -- the helper's libssl, its libcrypto, the consumer's libssl, its libcrypto -- and both of each side
  (stand-ins built in the job, ELF too) to be warned, by qbConfig.cmake's own warning naming each major. A prefix
  installed without QUIC is refused (exit 2), nothing to prove. Before the lane's first run the script was run on
  macOS only (Mach-O, `DYLD_PRINT_LIBRARIES`, the system's LibreSSL set aside), green there against a qb installed on
  copied Homebrew kegs (openssl@4, libngtcp2 1.25), where each of fourteen mutants of the installed qbConfig.cmake and
  FindNgtcp2.cmake fails it -- the warning made a status line, nothing read, the verdict inverted, the comparison
  skipped, the consumer's libssl read in the helper, either side's libcrypto read as its libssl, the verdict blind to
  any one of the four libraries, the warning naming libngtcp2 by another path than the helper found, the warning cut
  to its head, its text said otherwise, and its words said as an author warning on one major; seven of those passed
  earlier versions, which did not check a warning's kind, put each library alone on another major, read a warning's
  text inside it, nor looked for its words said otherwise. Since QB-1256 (under Changed) the report is qb not found,
  and the script expects that report.

- **Create an actor on another core while the engine runs: `qb::spawn_on` and `qb::Spawner` (Huly QB-54).**
  `Main::addActor` works before `start()` only and `Actor::addRefActor` creates on the caller's own core, so an
  elastic pool or a shard placed on a core with room needed a hand-written factory actor per core. `co_await
  qb::spawn_on<A>(ctx, core, timeout, args...)` asks the `qb::Spawner` service of `core` -- added to each core that
  accepts run-time creation -- to run `addRefActor<A>(args...)` there: the core's own admission, constructor and
  `onInit()`, on its own thread. It answers a `qb::spawn_result` once the actor is active: `spawned` with its id,
  `refused` when the core admitted nothing (no slot, a service of that tag already there, teardown, a constructor that
  threw -- the spawner contains it, the core keeps running -- or an `onInit()` failing before its first suspension,
  whose admission the core rolls back), `not_ready` with the id when an async init failed or outlasted the timeout,
  `unreachable` when no spawner took the request (none there, a core the engine does not run, one that ended first);
  a timeout of zero or less sets no deadline of the spawner's (the core's activation deadline, 5 s by default, still
  ends an init that never completes: `not_ready`), and the caller sets none in any case (the entry under Fixed). The arguments are taken by value and travel in a type-erased
  factory behind a `shared_ptr`: only its pointer crosses the mailbox, so any movable argument works, a `std::string`
  included. No actor pointer crosses a core. The caller registers `qb::SpawnRequest`, as for any `qb::ask` exchange;
  the spawner owns nothing it creates. Proven when it landed by `qb-core-test-system-spawn-on` (12 cases, driven by the test kit:
  another core and the caller's own, the actor running and reachable there, the arguments moved, an async init waited
  for, a failure before and after suspending, a service already there, a core without spawner and one that does not
  exist, eight spawns in flight, a caller without the registration, a throwing constructor, a zero timeout, a timeout
  of `max()`, the core's activation deadline), green under ASan+UBSan, TSan and C++23, 10 repeats, and by eight
  mutants of the pattern, all caught. An independent review then found the throwing constructor stopping the target
  core and the zero timeout answering `unreachable` at the 250 ms grace with the actor's id lost; both fixed, each
  with its case and its mutant. A second review found the docs promising a zero timeout no deadline at all, when the
  core's activation deadline still applies (worded now), and a timeout of `qb::duration::max()` overflowing its grace
  (saturated then: the grace is gone since, the entry under Fixed); the arguments are pinned in the frame, as `ask_emplace` pins them (Huly QB-213).

- **An actor test kit: `<qb/testkit.h>`, namespace `qb::test` (Huly QB-57).** Every test of actor code had the same
  scaffolding -- an engine, a hand-written driver actor, `std::atomic` globals, a guard proving the driver ran, a
  stop, a join, a `hasError()` -- and qb's own suite rewrote it in each file. `qb::test::TestKit` owns a `qb::Main`
  and runs ONE scenario, a `task<void>(qb::ScopedCoroContext)` coroutine, on a driver actor it adds itself; the engine
  stops the moment the scenario returns or throws, a watchdog (10 s by default) stops it if it never ends, and `run()`
  returns a `qb::test::RunResult` (`completed`, `timed_out`, `engine_error`, `error`, `describe()`).
  `qb::test::TestProbe<Events...>` records a copy of every event of the announced types it receives, one FIFO per
  type; its id is the destination handed to the actors under test. `co_await qb::test::expect<E>(ctx, probe, timeout)`
  yields the next recorded `E` as a `std::optional<E>` -- at once when one waits, else the first to arrive -- and
  `qb::test::expect_none<E>(ctx, probe, window)` is true when none arrived, consuming nothing. Both are a `qb::ask` of
  the probe through one non-template exchange, so a probe may live on any core and one driver serves every probe; the
  exchanges a scenario asks other actors with are named to `run<Asks...>()`. A timeout is a lower bound, on the
  probe's clock, the only one (the probe answers at its deadline, and the asker times nothing); nothing is dropped --
  an event handed to an expectation is lent until the scenario acknowledges it, an expectation the scenario abandons
  (the losing branch of a `when_any`) is withdrawn as its frame ends, what it was lent going back to its place in the
  queue at once, and the probe watches every asker, so a killed one's waiters and loans are let go of the same way;
  an expectation of a type the probe does not record throws `std::logic_error`, and one of a probe that is gone
  `qb::test::probe_gone_error`. Header-only and additive; no test framework required (the kit's own tests use
  GoogleTest). New guide `readme/6_guides/testing_actors.md`. Proven when it landed by `qb-core-test-system-testkit` (27
  cases: the FIFO and the sender, a timeout, a late arrival kept, `expect_none`, two waiters oldest first, a probe on
  another core, the wrong probe, `run<Asks...>` and the timeout without it, a throwing scenario, the watchdog, a
  failed start, one run per kit, an abandoned expectation and an acknowledged one, the withdrawals, a killed asker's
  waiters and its loan, on its core and across cores, the arrival order of loans given back together and of a dead
  asker's, a probe of `qb::DownEvent` and the watch's answer it keeps out, a late acknowledgement, a timeout of
  `max()`), green under ASan+UBSan, TSan and C++23, 20 repeats, and by eleven mutants of the kit (ten caught; the
  eleventh -- a zero wait parked instead of answered at once -- is behaviour-equivalent). An independent review then
  found an abandoned expectation swallowing the next event; the loan fixes it, and three mutants of it are caught. A
  second review found three gaps of the loan, fixed too: loans that expired together came back in reverse order,
  breaking the per-type FIFO; an abandoned waiter still queued was lent each event in turn for two seconds, so a live
  expectation behind N of them waited up to 2 s × N -- and an `expect_none` could see "absent" while the event sat
  with a dead waiter; and an acknowledgement arriving after its loan expired left the event served twice. Each
  recorded event now keeps its rank of arrival, an abandoned expectation withdraws itself
  (`detail::ExpectationWithdrawn`), and a late acknowledgement took the copy given back out again while it was still
  recorded -- until a loan stopped timing out at all (the entry under Fixed). A third review found a killed asker's waiters still parked (its scope is cancelled first, it withdraws
  nothing), each next event lent to them for two seconds: the probe now watches every asker (`watch()`) and, on its
  `DownEvent`, drops its waiters and gives its loans back at their rank; five mutants of it -- no watch, no waiter
  dropped, no loan given back, a loan given back at the head or at the tail of its queue -- are caught. A fourth
  review found that fix taking every `qb::DownEvent`: a probe asked to record the type recorded none, and one an actor
  under test sent about a live asker dropped its waiters. Only the core's answer to the probe's own watch -- an asker
  it watches, as the source -- is the probe's now; any other is recorded when the type is, and a dead asker's loans go
  back oldest event first, so a waiter parked meanwhile takes them in arrival order; six mutants of it are caught. The
  shape is all the probe reads: a DownEvent an asker sends about itself is taken as its death, which the docs now say,
  and the watch's answer is pinned out of the queue (the fifth review).

- **Varint-prefixed and netstring framing (Huly QB-80).** `qb/io/protocol/varint.h` brings the base-128 varint
  codec protobuf and MQTT share -- `varint::decode<Policy>` with five verdicts (complete, incomplete, over-long,
  overflow, non-canonical), `encode`, `encoded_size`, `encode_header` -- under two policies that are never
  confused: protobuf's (ten bytes, any 64-bit value, an over-long encoding accepted) and MQTT's Variable Byte
  Integer (four bytes, 268 435 455, the minimal encoding required). On it, `varint_prefixed` /
  `varint_binary<IO, Policy, LeadBytes, MaxPayload>` frame `[lead bytes][varint length][payload]` streams: one
  lead byte frames an MQTT control packet whole, its type and flags reaching the handler in `message::frame[0]`.
  `qb/io/protocol/netstring.h` brings Bernstein's netstrings, `netstring<IO, StringTrait, MaxDigits, MaxPayload>`
  and the zero-copy `netstring_view`. Both are inspection-only framers (the rule the protocols guide sets for a
  new protocol): they consume nothing and report the whole frame, so an empty payload -- an empty protobuf
  message, MQTT's `PINGREQ`, `0:,` -- is a frame of its header alone and is delivered, where `size_as_header`
  refuses a zero. Two bounds hold at the prefix, before a byte of the payload is waited for: the payload bound,
  by default the largest payload whose whole frame fits `QB_MAX_MESSAGE_SIZE` (`varint::default_max_payload<Policy,
  LeadBytes>()`; for a netstring the cap minus the digits, the colon and the comma), and the I/O component's own
  `max_message_size()` -- the cap it runs with, `set_max_message_size()` included -- which the io itself applies
  only once the whole frame is buffered. A netstring's length is refused at the digit that shows it is wrong, the
  colon not waited for, and its bound is also capped by what `MaxDigits` digits write. The decoded header is cached
  while the payload arrives; the bounds are checked at compile time against `size_t`, and a length one digit past
  what a `size_t` holds is refused before it can wrap, so no peer can wrap a frame size. `Header(n)` on both is
  the inverse of the decoder, for the sending side; it throws `std::length_error` past the bound. An MQTT control
  packet is framed by `varint_binary<IO, varint::mqtt_policy, 1>`; what an MQTT module still needs from the I/O
  component -- a `DISCONNECT` queued before a protocol-error close -- is stated in the protocols guide.
  Witnessed by a unit suite on the framing probe (the codec at every group boundary and at every split of a
  three-, four- and ten-byte varint, both policies' refusals at two to four bytes, byte-by-byte framing across one-
  and multi-byte prefixes, both sides of the payload bound, a component's runtime cap, the MQTT lead byte, every
  netstring refusal before and at the colon) and a loopback echo of each protocol; benchmarked beside
  `size_as_header` and `byte_terminated` in `qb-io-bench-framing-scanners`.

- **`channel<T>::waiter_census()` and `liveness()` (Huly QB-273)** -- the parked parties of a channel right
  now, as a `channel_waiter_census {receivers, senders, selects}`: the size of its ring of receivers and the
  counters of its two lists, senders and select registrations, at the cost of `size()`. Since the timed waits
  and the selects retract their entries (Fixed, below) it is a census rather than a history; one transient is
  counted, the resolved node a multi-channel `select()` keeps on the channels that did not win until its
  awaiter is destroyed -- the rest of the turn, longer for a named awaiter. And the channel's liveness token,
  a `std::shared_ptr<bool const>` returned by value, `true` while the channel exists, which a `select()`
  copies before registering so it can tell a channel it may retract from, from one it must not touch.

- **Coroutine suspension tracking cost instrument (Huly QB-248).** Four cells in
  `qb-io-bench-observability-overhead` run the same 65536-step chain -- a root task awaits a child
  that yields once to the ready queue, so every step pays the root's task await (a transfer), the
  child's yield and the child frame's destruction, the three places an awaiter or a promise of qb
  tests the tracking gates -- with tracking off, with the root spawned under a name (the destructors'
  gate alone), with tracking on, and with tracking on plus the public `dump()` every 64 steps. The
  first child takes the in-flight view through that dump after its yield (the root awaiting a task
  and itself on its yield with tracking on; the root alone, named or not, with it off), one dump per
  batch in every mode; count, checksum, dump count and the tracking flag complete the oracle, outside
  timing. Measured on an M4 Pro (Apple clang, the root `benchmarks` preset, three physical copies a
  side, eight paired rounds, 48 processes, A/A floors 0.2-1.6 % with one slow process in the On
  cell): 14.3 ns a step with everything off; a name on the thread costs 3.9 ns per child frame
  destruction (+27 %); tracking on costs 34.4 ns a step, 17.2 ns per recorded suspension with its
  erase (x3.4); 1024 dumps of one entry add 2.3 ns a step, about 150 ns a dump, inside the band of
  the On cell. The cells sit in `dev/bench/instrument-cases.txt`, not in the gate; four mutants (the
  tracking disarmed, the yield skipped, a dump skipped, a late disarm) are refused.

- **The HTTP request targets that are not URIs: `qb::io::uri::origin_form(target)` and
  `qb::io::uri::authority_form(target)` (Huly QB-1177).** `qb::io::uri` reads a URI reference (RFC 3986 §4.1), where
  a text that begins with `//` is a network-path reference -- `//evil.test/x` names the host `evil.test` and the path
  `/x` -- and `example.com:443` is the scheme `example.com` and the path `443`. An HTTP/1.1 request target in
  origin-form is an absolute path whose first segment may be empty (RFC 9112 §3.2.1), and the request's authority is
  its `Host` field; the target of a CONNECT request is in authority-form, a host and a port (§3.2.3). qbm-http's
  HTTP/1.1 server read its targets as references, so a client chose the host its handlers saw and the route they
  served. `origin_form()` reads the target as the constructor does with nothing in it read as an authority: the path
  keeps every byte (`///x` is `///x`, where the reference reading kept one slash of three), and the query map is the
  same; `is_valid()` is false for a text that does not begin with `/` or holds a path byte a request target may not
  hold (QB-1187 below; the query and a fragment are read as the constructor reads them). `authority_form()` reads
  the host and the port, IP literals included, no scheme, the path `/`; `is_valid()` is false without a port or a
  host, with a userinfo, a second colon in a reg-name, a path, a query or a fragment, and the host's characters and
  the port's digits are judged as in a reference's authority (an IP literal is not checked to be an IPv6 address):
  a server checks the authority itself, as qbm-http's `origin::is_request_authority()` does. `read_origin_form(target)`,
  `read_absolute_form(target)` and `read_authority_form(target)` give the same readings INTO an existing uri -- the
  text replaces `source()` and the components are parsed in place, no other uri being built -- and return
  `is_valid()`: what they save a server is a uri built apart and moved into its message, measured below; they reuse
  only the storage the uri already holds, none in qbm-http's HTTP/1.1 parser, which rebuilds its message for every
  request. qbm-http's HTTP/1.1 parser first read every target into a uri built apart and moved into the request: two
  moves of its strings and its query map, 830 instructions a request on
  g++ 14, 54 ns of a 263 ns parse of a two-line GET (`qbm-http-bench-http1-parser`, `BM_Http1Parse_WholeBuffer/corpus:0`,
  3 physical copies a side in a seeded order, +20 % with a 1.2 % A/A band); read in place, the same parse executes 767
  fewer instructions a request (5 126 -> 4 359 against 4 076 before the train, the rest QB-1186's Host check) and the
  cell reads 265 / 329 / 272 ns -- the previous release, the train, the train with this reader (ratios 1.238 and
  1.026 [1.022, 1.033]); the fragmented parse of the same request is level with the previous release again (314 ->
  313 ns) and the byte-at-a-time parses keep the train's gain (0.86 and 0.70). A copy or a move carries either
  reading, as for every uri (QB-351). The six readings are `noexcept`: a query map that cannot be allocated leaves a
  uri that is not valid, and so does the copy of the text in the in-place readers, which return `false`; the
  factories take a text their caller copied, a by-value parameter whose copy throws in the caller (Fixed, "A
  `qb::io::uri` read or parse that cannot allocate is reported as a failed read"). The reference parse is unchanged;
  the private parse() takes the reading as an enumeration, never a `bool`, so `uri::parse("...")` with a string
  literal still names the public factory.

- **A server reads `[`, `]` and `|` in a request path, as browsers send them: `qb::io::is_request_path_character()`
  and `qb::io::uri::absolute_form(target)` (Huly QB-1187).** RFC 3986 forbids those three octets in a path, and the
  WHATWG URL Standard's path percent-encode set leaves them as they are (§1.3 of the Living Standard of 19 October
  2026), so a browser follows `/search/a|b` or `/doc/[1]` without encoding them: measured on macOS, WebKit (Safari
  26.6.2) and Node 24's `fetch` send all three raw, Chrome 156 `[` and `]` (it encodes `|`). `origin_form()` refused
  them, and qbm-http answered such a request 400. `is_request_path_character(c)` is `is_path_character(c)` and `[`,
  `]`, `|`, and the readings of a request target a server received -- `origin_form()` and the new `absolute_form()`
  -- read their path with it. `absolute_form(target)` reads an HTTP/1.1 absolute-form target (RFC 9112 §3.2.2), and
  the text an HTTP/2 or HTTP/3 server composes from `:scheme`, `:authority` and `:path`, as the constructor reads it
  but for that path; `is_valid()` is false without a scheme followed by `//`. No other octet is added: not `\`, which
  a browser turns into `/` in an http URL and Windows takes for a separator, nor `^`, which the standard
  percent-encodes since whatwg/url#846 (2025) and no browser measured sends raw, nor a space, a control, `"`, `<`,
  `>`, `` ` ``, `{`, `}` or a byte past 0x7F. A URI a client builds keeps its meaning: the constructor reads a URI
  reference (RFC 3986), and `uri("http://h/a|b")` is invalid as before. The callers of the changed readings are
  qbm-http's `origin::request_target_uri()` and `origin::request_uri()`; `origin_form()` had no other. `parse()`
  reads a path from a 256-entry table of the two sets, one lookup a byte, where it called the predicates: a first
  version with one loop per set cost `origin_form("/health")` 1.25 ns more than the base, and the table makes every
  reading faster. Measured against `a904abf6`, each side linked to its own library (3 copies of each binary, a seeded
  order, 8 rounds, a quiet host, macOS arm64): `origin_form("/health")` 12.8 to 9.5 ns, `origin_form` of
  `/api/v1/users?name=alice` 147.1 to 136.5, the constructor on a 43-byte URI 175.5 to 167.7; the per-byte test pins
  the table to `is_path_character()` and `is_request_path_character()` for each reading.
- **`scripts/check-header-linkage.py` refuses a `thread_local` static member read before its inline definition
  (THREAD-WRAP, Huly QB-1246).** A `thread_local` static data member declared in its class and defined `inline` after
  it -- `listener::current`, whose type is its class -- may not be named in code between the class's opening brace and
  that definition: a member defined in the class body, a nested class or a template written above. On Darwin clang
  gives the variable's thread wrapper the linkage of the declaration the translation unit's first reference names, so a
  reference from the class emits it strong, and two such units in one link are a duplicate symbol: `listener::release()`,
  written in the class during this cycle, made five qbm-http test binaries fail to link on macOS under TSan, and the
  runner's ld warned in every TSan build. A class template and an unevaluated operand (`sizeof`, `decltype`, `noexcept`,
  `alignof`) are not reported: their wrapper is never strong. `--min-thread-wraps N` refuses a pass that paired fewer
  members, and the format-check lane passes `1`. Its VAR-DEF rule also refuses, since this change, a class's static data
  member defined out of class `const` but not `inline` (`const int C::k = 5;`): `const` gives internal linkage to a
  namespace variable only, and that definition is a strong external symbol the script passed.

- **`scripts/check-abi-macro-split.py` reads what a build-mode conditional declares at class scope, whatever its
  declarator (Huly QB-1284).** Its member rule matched `Type name;` alone. A data member with a default member
  initializer under `#ifndef NDEBUG` -- `unsigned int _pass = loop_iteration();`, written in this cycle and caught by
  hand -- passed it, and so did a pointer or a reference in qb's own style (`T *p;`), east const, a type of several
  words, a bit-field, several declarators, template arguments that hold parentheses, a nested name, a pointer to
  function, an attribute, and a declaration written over two lines. The script now follows a header's braces and its
  conditionals -- each branch read from the scope its `#if` began in --, and at class scope it refuses, under `NDEBUG`,
  `_DEBUG` or `DEBUG` (and the optimizer's `__OPTIMIZE__` and `__NO_INLINE__`, since its eighth pass: below), every
  declaration that is not a member function, a static member, a `using` or a `typedef`, a
  friend, a `static_assert`, a template or a nested type: the data members, each of those forms among them. It refuses
  there too a virtual function (`virtual`, `override`, `final`), a line of a class head -- a base class --, and the
  alignments it did not name: `__attribute__((aligned))`, `[[gnu::aligned]]`, their `packed`, and the alignment macros
  the headers define. A macro defined inside such a conditional governs as the macro it derives from, and its
  expansion at class scope is refused; `qb::debug`, the constant qb/io.h derives from `NDEBUG`, is refused as a
  template argument, an array bound or the operand of `alignas`, under a conditional or not. A static member and a
  forward declaration under the conditional, which the shape rule reported, are accepted: neither is part of an
  object. Outside class scope the shape rule stands, and what the reading still misses is listed in the script's head.
  A conditional is read WHOLE, its continuation lines joined to it: `#if defined(X) \` / `&& !defined(NDEBUG)` names
  a build-mode macro. A macro derived from one -- defined under such a conditional, or whose replacement names a macro
  that is (`#define QB_FIELD QB_DBG(int x;)`) -- is refused in a type alias WHEREVER it stands (`using id_type =
  QB_ID_T;` at namespace scope, under no conditional: the defect of 2026-08 through a macro), as in a class head and at
  class scope. An alignment is seen in any position of its list (`[[nodiscard, gnu::aligned(8)]]`,
  `__attribute__((unused, aligned(8)))`, `__declspec(noinline align(8))`), an `#include` at class scope under the
  conditional is refused, and a member function named in capitals (`void RESET();`) or one that returns a pointer to
  function (`void (*get())(int);`) is no longer taken for a data member -- a name the headers `#define`, or with the
  project's prefix, stays a macro's. And a header whose braces the script cannot follow -- its structural rules are
  then off for that header -- is an error of its own, where the run printed a note and passed, unless a line of the
  header says why (`// abi-lint: unfollowed <reason>`).
  Those two readings each let a data member through, and no longer do: a name in capitals behind one type is a
  function's own only before what ENDS a function's declarator -- `int DEP_ATTR(8) debug_x;` invokes a macro behind its
  type and declares a member, and so do an array's bound, a bit-field's width or a second declarator behind the
  parenthesis --, and `(*name ...)` declares a function only where a parenthesis stands directly behind the declared
  name: `void (*hooks[sizeof(void *)])(int);` is an array of pointers. A third let one through, and no longer does: a
  parenthesised declarator that begins with a name before its `*` -- a pointer to function declared with a calling
  convention or a macro, `void (__cdecl *hook)(int);`, `void (WINAPI *hook)(DWORD);`, `int (DEP_UNUSED *p);` -- was
  read as a function's parameter list; it is a declarator where it stands directly behind the declaration's type,
  and a parameter list behind a name (`void RESET(Event *other);`) or behind the class's own name, as its
  constructor's. A pointer to member's operator is its class's qualified NAME before the `*` (`Event::*`,
  `A::B::*`, `T<int, long>::*`), behind a calling convention or a macro too: a parameter's type words before that
  name no longer make a data member of a member function or a constructor whose parameter is a pointer to member
  (`void visit(int Event::*field) const;`, `Event(int Event::*f);` -- qbm-pgsql's error class defines one, read with
  the member behind its body as one declaration), and a pointer to member of a template-id of two arguments or
  behind an attribute (`void (__attribute__((cdecl)) Event::*pm)(int);`), which passed, is refused. Three shapes that
  still passed are refused: a
  macro such a conditional defines that CARRIES the declaration -- `#define QB_ID_DECL using id_type = std::uint16_t`,
  an alias or a type's definition in its replacement, refused at the `#define` and, for a macro that carries one
  through a derived macro, where it is expanded outside class scope --; an alias behind an attribute or a macro that
  takes no `;` (`[[maybe_unused]] typedef QB_ID_T id_type;`); and a conditional continued through a block comment
  (`#if defined(X) /* ...` / `... */ && !defined(NDEBUG)`: a comment is one space before a directive is read).
  The reading of a parenthesised group asked for PROOF of a declarator, and a group it could not prove one was a
  parameter list: six pointers to member that it had refused passed once the qualified name was tightened -- the
  class named with `template` (`void (T::template rebind<int>::*pm)(int);`) or four template-ids deep, and, behind a
  calling convention or a macro, any type the reader did not know (`decltype(x) (__cdecl Event::*pm)(int);`,
  `std::vector<std::vector<int>> (WINAPI Event::*make)(int);`, `DEP_NODISCARD Result (__cdecl Event::*pm)(int);`,
  `Event (DEP_UNUSED Event::*pm) = nullptr;`). A group is now read ON THE SAFE SIDE: a function's parameter list only
  where one stands -- behind a declared name that stands behind a type, or behind the class's own name --, where its
  inside reads as one or as nothing else, and where no second group, no initializer, no type's word and no name in
  lower case follows it; anywhere else it is a declarator, a declared name in parentheses (`int (x);`, which passed)
  or a macro's arguments, and the declaration a data member's, refused.
  The class of a pointer to member is read by a scan that counts its brackets, to any depth, with `template` and
  `decltype(...)`; a type's word begins no class's name (`void visit(int ::Event::*field) const;` was refused as a
  data member); an elaborated type before a parenthesised declarator declares (`struct tm (*clock_fn)(void);`, `enum
  Color (*pick)(int);` and `enum ns::Color c;` passed as forward declarations); `= 0` behind a parameter list is a
  pure-specifier, a virtual function's with the keyword or without (`void visit() = 0;` passed); and a class's name
  is read from its head (behind `public:` it was read as `public`, and a constructor of that class whose one
  parameter is a pointer was refused). What the reading of a group still takes wrongly, each way, is listed in the
  script's head, and each case of that list is a form of the control, planted as it is read. Time, as the final run of
  the script this entry ships reads it on a busy host (every figure of this entry is a bound that run checks, beside
  the value it measured): forty-six shapes of a hostile line at 2 000, 20 000 and 200 000 repeats are each read in a
  time that grows as the line does -- ten times the repeats, eight to twelve times the time for every shape that takes
  0.05 s or more at 20 000 --, each in under 6 s, the largest line 1.2 MB; the twenty-eight shapes an independent
  review timed at 500 to 32 000 repeats take under 2 s each. Of those, the round's first pass had made three quadratic
  and three were older (8 000 attributes before a function take over a second with 43067fca's script, through its
  command line, and with 466d3d55's 8 000 `X() ->` before a brace take more than 20 s and 2 000 nested `(*` end in a
  RecursionError); they take under half a second each, and a declarator nested deeper than sixty-four groups declares
  no function.
  A second independent review then found three things the third pass of this round had made worse, and they are undone
  first. A name in parentheses followed by a macro's call in lower case was a function again (`int (x)
  dep_guard(mu);`, refused by the round's first two passes): a group is a parameter list behind such a name only where
  it stands directly behind it (`int (max)(int);`). `operator` was looked for before the template arguments were taken
  out (`Bind<&Foo::operator()> (DEP_UNUSED *p);`, refused before the round): it is looked for on the text less them.
  And time: the pattern of a class's head read `a::b::c` as one name or as `a` + `::b` + `::c`, and tried every split
  where the head was no class's; the names of a group were walked by slicing; and every brace of one declaration read
  the whole declaration again, older than the round. In the same run, through the command line, bf105bbf's script
  takes over 4 s for each of a function whose elaborated return type holds 26 qualified names, twelve `a::b::c` in a
  row, a group of 640 000 names and 4 000 brace-initialized declarators (466d3d55's: under a second for each of the
  first three, over 3 s for the last); the script this entry ships takes under 2 s for each. An item of a class's head
  begins with `::` only
  where no name and no `>` stands directly before it, and `template` is no name behind a `::`; the qualifiers behind a
  function's parameter list read a run of `&` one way (with `&&?` repeated, 466d3d55's script is stopped at 30 s on a
  run of 1 000); the names of a group are walked by index; and a brace directly behind the declaration's own `=`, or
  behind `, NAME` where the declaration's last brace was an initializer's, is an initializer's without reading the
  declaration again -- a brace elsewhere, behind a type (`= int{0}`), a lambda's body, or in a declaration whose first
  64 characters hold `template`, still reads it again: a cost the script's head lists, with the two other quadratics
  older than the round (a declaration across many conditionals, a chain of macros defined in reverse order).
  Twenty-two shapes of the patterns and loops these changes touched, at 1 000 to 16 000 repeats, are read in a time
  that grows as the repeats do, each in under half a second.
  A declaration that declares a function AND something else passed whole: one parameter list made the declaration a
  function's, and the data member declared beside it was not read -- `int f(), x;`, `int x, f();`, `void f() const,
  (*g)(int);`, `int (*f(int))(double), x;`. A declaration read as a function's that holds a comma at its top level
  -- outside every group and every template-id, and not between the initializers of the class's own constructor --
  is now a data member's, refused: what it declares besides the function is not read, so two functions in one
  declaration (`void f(), g();`) are refused with it, one annotated line. A template-id is taken out whatever its
  arguments hold: `<<`, `<=` and `>=` between them were counted as brackets, and the comma of `std::array<char, 1 <<
  10> buf() const;` stood at the top level. Of the declarations at class scope that hold a parameter list and such a
  comma -- 123 in qb's headers, 141 in the three modules' --, every one is a constructor with its initializer list
  (260) or a template (4), and none is refused.
  An independent review then read the script on forms of its own, and "what the reading cannot resolve is a data
  member's, never a function's" was not what it did on every path; each of these passed, most since the structural
  reading began, and is refused now. A group was a parameter list wherever one may stand, whatever it held: `const Foo
  ((*p));`, `Event ((*next));`, `DEP_ATTR Foo ((x));` -- its inside is now READ, and a group, a number, a literal or
  an operator begins no parameter. Every group behind a name the scanned headers `#define` was one: with `#define
  dbg_attr(n)` in the tree, `dbg_attr(8) int x;` was a function, and the same line with the macro unknown was refused
  -- such a name is read as any name. In a declarator the first name behind the pointer operator was the declared one:
  `void (*__attribute__((unused)) fn)(int);`, `int (*DEP_ATTR(8) p);`. The first word of an initializer was read
  alone: `DEP_NODISCARD Ratio (r) = 0.5;` passed for a pure-specifier. Words the lists lacked: `void (*fn)(int)
  throw();`, `int x __attribute((unused));`. Names were joined across white space: `QB_ATTR ::ns::Foo (x);`. A keyword
  was read in the last 48 characters before a group, an identifier of 49 that ends in `catch` with it. The words the
  reading writes for itself were words of the source: `int operator_count;` was a function. A type written in capitals
  counted for nothing before a name in capitals: `SSL *ssl DEP_GUARDED_BY(mu);`, `DWORD n DEP_GUARDED_BY(mu);` -- and
  the first pass of this round had made a type of `decltype(...)` there, so that `decltype(x) DEP_FIELD(mask);`,
  refused until then, passed: it is refused again, and `decltype(x) RESET();` with it. A class whose head held a group
  that nothing explained, or an `=`, had its body read as a function's or an initializer's, with no note: `template
  <class T> requires std::integral<T> && (sizeof(T) == 4) struct Box { ... };` -- the last class keyword of a head
  makes it a class's whatever stands before it, and a template head whose brackets never close is the header's "braces
  not followed". An elaborated type with two names and braces was a type's definition (`[[maybe_unused]] struct tag
  mark{};`), and a type's definition behind an access specifier or an attribute passed whole (`public: enum class Kind
  { A, B };`: rule 3 read a line that begins with the keyword); `override` behind a trailing return type or an
  attribute was not seen (`auto name() const -> std::string override;`); an alias written over two lines, and an
  enumeration's underlying type under the conditional, were not read, and the comma of template arguments behind a
  pointer operator made a parameter list of a declarator (`const Foo (__cdecl *Tpl<int, long>::*x);`). Functions the
  reading refused for no reason are accepted: `= delete` and `= default` behind a parameter list, a name in two pairs
  of parentheses (`int ((max))(int);`, `void (*((get))(int))(int);`), `[ [gnu::cold] ]`, a pointer to member of a
  pointer to member, a return type of the global namespace behind a macro of the project.
  The second review also found what passed at every commit of the round, and each is refused now. An alias with a
  macro or a GNU attribute between its name and its `=` was read by no rule -- `using id_type QB_DEPRECATED("use
  EventId") = const char *;`, the 2026-08 defect decorated, `using id_type __attribute__((deprecated)) = ...` --: an
  alias is now `using` NAME, then what holds no `;`, `{` or `=` at its top level, then an `=` that stands behind no
  keyword `operator` (`using Base::operator=;` declares none), ONE definition that the line rule, the rule for an
  alias over several lines, rule 8 and the carrying macros all read. Behind keywords, an attribute or a macro and ONE
  type, a group whose inside is one name and a bound or an attribute was a parameter list (`const Foo (x[4]);`,
  `__attribute__((unused)) Foo (x[4]);`, `QB_API Foo (x[4]);`): it is a declarator. A macro whose replacement is a
  build-mode macro itself (`#define QB_CHECKED _DEBUG`, `#define QB_RELEASE defined(NDEBUG)`) governed nothing: it is
  derived. Rule 1 read a pack only in `#pragma pack`: `_Pragma("pack(push, 1)")`, `__pragma(pack(push, 1))`, qb's own
  `DO_PRAGMA(pack(push, 1))` and `#pragma ms_struct on` are refused under the conditional. A class head with a macro's
  call in lower case (`class dep_export(1) Box {`) had its body read as a function's, with no note: the header is now
  "braces not followed", rule 10. A derived macro in an enumeration's underlying type at namespace scope (`enum class
  Kind : QB_KIND_T { ... };`) was read by no rule: rule 8 reads an enumeration's head as it reads a class's. Digraph
  braces (`struct Event <% ... %>;`) were no braces, and the class was read at namespace scope. The markers were read
  in string literals: `"// abi-lint: allow x"` exempted the member it initialized, and `"// abi-lint: unfollowed ..."`
  silenced rule 10 -- a marker counts in a comment only. An enumerator under the conditional in an unscoped
  enumeration of no fixed type can change the enumeration's size (`debug_wide = 0x100000000`; any enumerator under
  `-fshort-enums`), and was accepted -- the control held two such enumerations as accepted forms --: it is refused --
  and, since the fifth pass, in an enumeration of any underlying type (below). A continued conditional was joined with
  a space (`#ifndef NDE\` / `BUG` read `NDE BUG`): it is spliced as the preprocessor splices it. And rule 3 at
  namespace scope read a definition behind an attribute, never behind a macro (`DEP_NODISCARD enum class Kind : T { A
  };`). Braces that macros supply on BOTH sides of a class are not in the header's text: the script's head states that
  limit, and the control plants it.
  A third independent review found that the fourth pass's own readings had made things worse, and they are undone. An
  alias whose name ends in `operator` (`using id_operator = const char *;`) was no alias: the text before the `=` was
  tested for that SUFFIX, where `using Base::operator=;` meant the keyword -- the name before the `=` is now read
  whole, and `using Base::operator+=;`, which the same test took for an alias, declares none again. Every brace of a
  declaration scanned the declaration's lines, n * n steps for a declaration of n lines: 64 000 lines of one brace
  each take under a second (over 5 s with the fourth pass's script), and the thirty-two growth shapes -- the fourth
  pass's twenty-two, review C's two of one brace a line, eight of the patterns this pass touched, at up to 128 000
  repeats -- grow as the repeats do, each in under 2 s. A group with a comma or a default argument at its top level
  behind a
  type was the one name and bound the rule meant (`QB_HANDLE_T open(Peer[4], int n);` was refused); a macro or an
  attribute behind the bound still makes it a declarator. A conversion function to an elaborated type, or a function
  returning one behind an attribute or a macro, was a class head the reading could not place (`operator struct Foo()
  const {`: the header "braces not followed"). A log level `::lg::Level::DEBUG` in a macro's replacement made the
  macro a derived one. An enumeration in a function's body had its enumerators refused (read again since the sixth
  pass, below); an unnamed one of constants alone stays refused -- `sizeof` of one of its enumerators reads its size,
  and `char pad[sizeof(k)];` beside it makes the record 4 bytes or 8 (compiled with Apple clang 21). A marker in a
  string before a real one on the same line hid it. And one regression of the third pass is undone: a function with a
  trailing return type `-> struct Foo` had its body read as a class, and the member declared behind it passed. The
  reading grows no further: what it still misses that the review found -- a base, an enumeration's underlying type or
  an enumerator in a branch other than the conditional's first, a `_Pragma` over two lines, a bound in digraphs -- is
  listed in the script's head, with a form of the control each, and so are its costs in time; and so is a layout split
  through `debug` named without its namespace in an alias or an enumeration's underlying type (`using tick_t =
  std::conditional_t<debug, std::uint64_t, std::uint32_t>;`), which a review of the compiled layout check found. That
  review also found what the reading is widened for: an enumerator under the conditional shifts the values of the
  enumerators behind it whatever the enumeration's underlying type -- with `checking` under the conditional in `enum
  class state_v : std::uint8_t { running, checking, stopped };`, `stopped` is 1 with NDEBUG and 2 without, and the
  record that holds it is 8 bytes both ways (compiled with Apple clang 21), so no layout check sees it --: the
  enumerator rule reads every enumeration at class or namespace scope (since the sixth pass, every enumeration), a
  fixed type or not, and an annotated line exempts the enumerator it stands on. Of the qb, module and example headers,
  none holds such an enumerator.
  A fourth independent review then found what the fifth pass's readings had left or made wrong, and the compiled
  layout check's own round measured two shapes no guard saw; each is answered as decided. A class head with a
  decoration before its name and a call in lower case behind it (`struct DEP_EXPORT(1) Box dep_final(2) {`) was read
  as a function's head, and a member under the conditional in its body passed, where the round's fourth pass refused
  it: such a head is a function's only where the group behind its second name reads as a parameter list or a
  function's qualifier follows it, and is "braces not followed" otherwise -- `struct DEP_ATTR(1) Foo make(int n) {`
  stays a function's, `make(Peer *p)` is unfollowed and a class head with an EMPTY call behind its name was read as a
  function's, both listed (the next pass refuses that class head, and the functions so written: below). One annotated
  enumerator exempted every enumerator of its enumeration: an annotation
  exempts the line it stands on. An enumerator the conditional supplies without writing it -- an X-macro the
  conditional derives, an `#include` under it in the body -- was not read, nor an enumeration whose underlying type a
  call spells (`enum kind : DEP_UNDERLYING(std::uint8_t) {`, read as a function's head); each is (an attribute's
  keyword or a qualified name in that head since the next pass: below). An enumeration in a
  function's body is read again: one whose enumerators only renumber those behind it, its type carried into a record
  by a deduced return type, was seen by no guard. A macro the headers `#define` as a pack or `ms_struct` pragma
  (`#define QB_PACK_BEGIN _Pragma("pack(push, 1)")`, `__pragma(pack(...))`, `DO_PRAGMA(pack(...))`), expanded under
  the conditional, is an alignment macro, and `ms_struct` is read as the pragma is written (`__pragma(ms_struct on)`):
  where `__pragma` is the compiler's own, the layout check skips it. An enumerator at the end of an enumeration, or
  followed only by enumerators with values of their own, shifts nothing and is refused all the same -- the set of
  values a consumer may pass differs --, listed with the annotation as the way through. And time: the line of each
  `qb::debug` hit was found by a scan of every line, and what stands before its bracket by a slice of the whole text
  before it -- 8 000 annotated hits take over 10 s with the fifth pass's script and under a second with this one --;
  the head lists every quadratic shape older than the round, with its time (two the pass itself added, which the next
  review measured, are linear since: below).
  A fifth independent review then found what the sixth pass's readings had left, and each is answered as decided. The
  decorated class head was read as a function's wherever the group behind its second name read as a parameter list
  (`struct DEP_EXPORT(1) Box dep_final(int) {`, `(a, b)`, `(tag<1>)`), `final` followed that group, or the class's
  name was qualified or a template-id (`ns::Box`, `Box<int>`), and a member under the conditional in its body passed
  -- 4 bytes with NDEBUG, 8 without, for each of the review's eight shapes (compiled with Apple clang 21) --: such a
  head is a function's only where nothing else can be meant, a parameter written with a type's keyword or as two names
  in a row (`make(int n)`, `make(Peer p)`) or a function's qualifier but `final` behind the group, and is "braces not
  followed" otherwise, a class head with an EMPTY call behind its name included. A function so written (`struct
  DEP_ATTR(1) Foo make() {`, `make(Peer *p)`) is refused with it, listed, and read as the function it is where `//
  abi-lint: allow <reason>` stands on its head's line (the next pass stops deciding: every such head is a class's, and
  the annotation exempts its own line alone -- below). The X-macro test read the whole of each line an enumeration
  touches: an enumeration beside a logging macro on its line (`enum class st : std::uint8_t { a, b }; QB_TRACE("f");`)
  was refused; it reads the enumeration's own text. Apple clang's `#pragma options align=packed` and `#pragma
  align=packed` under the conditional passed -- a record of 5 bytes without NDEBUG and 8 with it (compiled with Apple
  clang 21) --: they are alignments, in their `_Pragma`, `__pragma` and macro spellings. A macro is a pragma's where
  `_Pragma`'s string or `__pragma(...)` stands in its replacement, or a macro's call that begins as the pragma BEGINS
  it: a call of `pack` inside a string of a replacement made one (`#define QB_HELP "call run(pack(x)) first"`), and so
  did the word `ms_struct` as a call's argument. An enumeration's head with an attribute's keyword or a qualified name
  before its underlying type's colon (`enum __attribute__((deprecated)) kind : dep_underlying(std::uint8_t) {`, `enum
  outer::kind : dep_underlying(int) {`) was read as a function's; an enumeration whose declaration began on a governed
  line -- a `case` label, a macro's call with no `;` -- or whose keyword stood behind a macro in capitals in a
  function's body had its enumerators unread (the value behind the enumerator is 1 with NDEBUG and 2 without, in
  each): the enumerator rule asks the line of the enumeration's keyword, and says the enumerators unless the rule that
  refuses that line, or an annotation on it, takes the definition whole; and `#include_next` and `#import` are
  inclusions. And time: two of the sixth pass's own readings grew as the square of a count -- 16 000 enumerations on
  one line beside a derived macro, 16 000 macros defined as pack pragmas: over 20 s each with the sixth pass's script
  --, and an older loop with them (16 000 alignment macros beside as many plain ones: over 10 s with 466d3d55's script
  and with the sixth pass's): a name is looked for among the macros by the words of a text, and each of the three
  reads in under a second; the forty-six growth shapes of the round, this pass's thirteen among them, grow as the
  repeats do, each in under 3 s.
  A sixth independent review then found the decorated head read the wrong way round still, the hole moved and not
  closed, and the reading stops deciding. A class head that holds a class key and is not surely a class's -- a
  decoration with no call before its name, as qb spells its own (`class QB_API socket dep_final(2) : base {`, at no
  commit of the round refused), a group that begins as no parameter does (`dep_aligned((int) n)`,
  `dep_aligned(sizeof(long) * k)`), anything behind the group (`dep_final(2) dep_abi(3)`, `dep_final(2) DEP_HOT`), or
  `// abi-lint: allow <reason>` on its line, which read a whole class body as a function's and said nothing of it at
  any later run -- left a member under the conditional passing: 4 bytes with NDEBUG, 8 without (compiled with Apple
  clang 21); of the review's 31 920 class heads the seventh pass's script accepted 29 268. Every head that holds a
  class key and that the reading does not place for sure is now read as a class's, its body with the class rules, and
  no evidence of a function is weighed: the 31 920 are refused. Only what no class head holds says it is none
  (`operator` or a trailing return type's `->` before the key, an `=` behind it). The price is on the visible side,
  measured first: a function that returns an elaborated type has its body read as a class's, a statement under a
  build-mode conditional in it, or a derived macro, refused and answered by `// abi-lint: allow <reason>` on that line
  -- 13 such functions in qb's sources and tests, the three modules and the examples (headers and sources read alike),
  no line refused; 90 in the review's third-party corpus, and 3 lines this script refuses over upb's headers -- 28
  with upb's `.inc` files read too, whose `port/def.inc` derives `UPB_ASSERT` and `UPB_ASSUME` from NDEBUG --, in
  inline functions that return a `struct upb_*` pointer. The annotation exempts the findings of the line it stands on
  and nothing else; a bare marker is an error on any line; every run lists each annotation and whether it exempted a
  finding, and counts them in its last line; and the closing lines tell a refused line (annotate it) from braces not
  followed (no `allow` answers it). A line is the compiler's: a header is split at a line feed alone, after `\r\n` and
  `\r` -- `#ifndef<FF>NDEBUG` was read as `#ifndef` with no name, and a comment's tail behind U+2028 as `#endif` (4 /
  8 bytes each). A `#pragma` continued by a backslash is read whole (`#pragma \` / `pack(push, 1)`: 8 / 5 bytes).
  Every line inside an enumeration's braces is its body's -- a value under the conditional inside the value's own
  braces (`a = int{` / the conditional / `},`), an X-macro in the `#else` of a platform conditional were unread --,
  and an annotation on an enumeration's keyword's line exempts the enumerators under its conditional, never one under
  another. A derived macro written last in a class's body with no `;` behind it (`QB_DBG_FIELD` then `};`) was dropped
  at every commit of the round, for a sure class too: it is read as the `;` would have it. `__OPTIMIZE__` and
  `__NO_INLINE__`, which GCC and Clang define from the -O level a consumer's CMAKE_BUILD_TYPE gives, are build-mode
  macros (`#ifndef __OPTIMIZE__` / a member: 8 bytes at -O0, 4 at -O2); qb's headers, the modules' and the examples'
  hold none under them (in the corpus, fmt's base.h has one line refused anew: a pragma macro's call with no `;` under
  `!defined(__OPTIMIZE__)`, read with the alias behind it). `__OPTIMIZE_SIZE__` is listed, not read: libev's fallback
  in qb's ev.h derives EV_FEATURES from it under `#ifndef EV_FEATURES`, which the generated ev_config.h always defines
  first, and read as one it refuses 68 lines of qb's src that no build compiles so. The control copies the tree's
  content, a symbolic link followed (it wrote its first plant into a tree given through a link), and its last line
  says its own time -- under fifteen minutes on the round's host, at least a tenth less than the same bytes take
  without the rewrites for speed. And time: this pass's eight growth shapes grow as the repeats do, but the two of an
  enumeration across n conditionals, as the square (as at e4ab6114: the head's listed shape); the script reads qb's
  src in about three quarters of the time the same reading took -- a run of blanks fed to the reader as one, the text
  between comments and literals copied whole, every brace of the trees and of the corpus read as before --, and the
  control's time with it.
  What is still read wrongly is, each way, in the script's head, with a form of the control for each sentence of it:
  misses where a macro from outside the scanned roots spells a declarator, a type or a specifier and the text reads as
  a function's declaration (`Event (DEP_UNUSED *next);`, `Flags DEP_FIELD(mask);`, `int *DEP_NONNULL (p);`, `void
  check() const DEP_OVERRIDE;`), the other misses the head names (`qb::debug` without its namespace, in a member's
  type, an alias or an enumeration's underlying type, a build-mode macro in an expression, a macro defined outside the
  roots, a directive spelled with a digraph, an alignment attribute over several lines, braces a macro supplies, an
  excluded file, a base or an underlying type in a branch other than the conditional's first, a bound in digraphs, a
  class or an enumeration defined inside a macro's arguments, an `#include` in an enumeration's body of a header that
  holds the conditional, a pragma's call behind other tokens of a macro's replacement, `__OPTIMIZE_SIZE__`, a width a
  constant derived from a build-mode macro selects -- the compiled layout check's, and nothing's in a class template
  no header instantiates), and functions refused, one annotated line each (`DEP_NODISCARD Result RESET();`, `void f()
  dep_cold;`, `void visit(Foo (x[4]));`, `QB_HANDLE_T open(Peer[4]);`, a statement under the conditional in a function
  that returns an elaborated type -- or an `enum E` where the head reads as an enumeration's --, a name under the
  conditional in the braces that initialize a variable of an elaborated type, `#define QB_SEND(x) send(pack(x))`
  expanded under the conditional), as a type defined in a function's body and an enumerator that shifts no value
  are. What left those lists with the eighth
  pass: a class head with no decoration and a call behind its name (read as a class's), the functions behind a
  decoration that were not followed (read as functions where no line of their body is governed), and an enumerator in
  a later branch of a conditional (every line of the body is read). The control plants
  each shape this entry names beside the form it must still accept, and a form for each sentence of the script head's
  lists of what it misses and refuses (its costs in time are the growth shapes', not the control's), with `_DEBUG` and
  `DEBUG` among the conditions: on this script 381 forms are refused and 233 accepted, none missed. Of the 202 single
  replacements in the script that the passes of this round and its first review wrote, 24 undid code that is no more;
  of the 178 that apply, 159 turn a form of it to MISSED, ten are held by the time of the growth shapes and one by a
  check of the template pass's own; seven change the reading of no declaration found among the forms and the fuzz's
  rows (over 150 000) nor in six trees, and one -- the class head's sure test, which the eighth pass's class reading
  now doubles -- only where a declaration ends, no finding with it. Applied alone to the tree as patches, with the
  CMake files' own (194), each is held by the suite it names. Each of the fourteen the second review wrote turns a
  form to MISSED.
  qb's headers, and the three modules', are clean under it, each followed brace by brace.

- **`qb-core-test-unit-abi-layout-modes`: the compiler, not a reader of the text, is the authority on qb's build-mode
  ABI rule (Huly QB-1284).** `scripts/check-abi-macro-split.py` reads the headers' text, and five review rounds each
  found shapes it reads wrongly. `scripts/check-abi-layout-modes.py` compiles ONE translation unit of qb's headers --
  every header of `src/qb`, the five umbrellas first, less the event loop's C headers, the vendored libraries' headers
  (their records are reached through qb's own) and those of a capability the build lacks -- with `qb-core`'s own
  flags, read from CMake when the build is generated, in seven modes, each a build: `-DNDEBUG -O2` (CMake's Release
  and RelWithDebInfo), `-O0` (Debug), `-DNDEBUG -Os` (MinSizeRel), `-D_DEBUG`, `-DDEBUG` and `-D_DEBUG -DDEBUG` at
  `-O0`, and `-O2` without `NDEBUG` -- the optimizer's level is a build mode too: GCC and Clang define `__OPTIMIZE__`,
  `__OPTIMIZE_SIZE__` and `__NO_INLINE__` from a consumer's `-O`, its build type, and a width `NDEBUG` and
  `__OPTIMIZE__` select together differs between Release and Debug alone (review A4-F MINOR 2) --, with
  clang's `-Xclang -fdump-record-layouts-complete -Xclang -fdump-record-layouts-canonical`, and compares the layouts
  between the modes record by record: a member's canonical type (an alias counts for the type it names), and, through
  a second compile that probes every member of a record of every mode whose type may be an enumeration -- its type
  taken from the member by `decltype`, so a const or volatile member, an enumeration a typedef names and an unnamed
  one are probed alike, and by its type's spelling too, the only probe of a closure's capture, a local class's member
  or an enumeration held through `std::atomic` --, that enumeration's underlying type, its size and its signedness: a
  width the next member's alignment absorbs, which a layout alone does not show, is seen. A probe is trusted only for
  the record it names, and that covers four shapes: no probe goes through a spelling that names several records (a
  local class named as a structure, a class or a union of the global namespace), nor names a type in such a scope; a
  probe whose second compile adds a layout under a key of the first named a stand-in its own spelling declared
  (`slot<struct key>` at namespace scope declares `::key`), and is dropped; and a member printed `enum ...` counts its
  probe only when the second compile holds that enumeration's probe in every mode (an alias or a namespace of the
  local class's name compiles the spelling for another entity); and every probe lays out a record keyed by the type it
  measured, `qb_abi_member_seen<N, T>`, and counts for a member only when T prints as the member's type in every mode
  -- a typedef-named enumeration, printed without `enum`, behind an alias, a namespace or an enumeration of its local
  class's name is measured as the other entity's type, and its probe does not count (review A4-F MINOR 4). A
  namesake enumeration of the global namespace, of one printed name, is not told apart, and the script says so. A type
  is read for its declarator after its last `::`, printed `enum ...` or by a typedef's name, through whatever scopes
  clang prints it -- clang 22 prints a local class of `operator==`, `operator*`, `operator&&`, `operator->*` or of a
  conversion to a pointer, a reference or a function pointer through the operator, whose `*`, `&` and parentheses are
  no declarator: review F's 54 kinds of function are each not probed on AppleClang 21, clang 22 and 23, where clang 22
  skipped five in silence. A member no probe reaches fails the run -- an enumeration whose name C++ cannot spell at
  namespace scope: one a function or its local class declares, one of a class template's specialization keyed by a local
  class or a
  closure --, and the failure says the way out: declare it where C++ can name it, out of the class template, an alias
  left in place, as qb's own are -- or, for an enumeration whose definition reads the template's parameter, the key
  out of the function. qb's own three are declared so now: `ask_awaiter`'s outcome is `qb::detail::ask_outcome`,
  `shared_task`'s state `qb::io::async::detail::shared_task_status` and the QUIC `io_handler`'s ended streams
  `qb::io::async::quic::detail::ended_stream`, the class templates' `kind`, `status` and `ended_stream` left as
  aliases of them (`tcp::connector`'s phase was, `qb::io::async::detail::connector_phase`). For code that named the
  nested ones: two specializations' `kind` (`status`, `ended_stream`) are one type now, so an overload on both is a
  redefinition, and an elaborated name, `enum qb::detail::ask_awaiter<E>::kind`, is refused (an alias takes no
  `enum`). A builtin type clang prints by a name a program may declare too (`nullptr_t`, which libstdc++ declares in
  `std` alone; `char8_t` under C++17 or `-fno-char8_t`) is taken for the builtin only when no probe of it compiles.
  Every record present in every mode whose layout differs fails it, whoever owns it: qb's, the vendored `uuids` (the
  public `qb::uuid`), `nanolog` (`NanoLogLine`, built in the consumer by `QB_LOG_*`) and `ska`, the standard
  library's, a local class or a lambda's closure -- a key that names several records (a local class's name, a
  closure's place in a template) differs when two modes each hold a layout the other holds fewer of, not when some
  modes hold more of them (a debug-only copy, an instantiation of their own: counted); so does a record of `qb`,
  `nanolog`, `ska` or `uuids` that some modes only declare, and a specialization of one of their templates that exists
  in some modes only: a mode may select it (a static or an inline variable of the type a mode chooses), or only those
  modes instantiate it (an `assert`, a function body); the run cannot tell them apart and takes the safe side -- the
  second is cleared by instantiating in every mode, outside the conditional, each record the finding names (a
  `static_assert(sizeof(T) != 0)`; for a closure a specialization's member initializer declares, the object,
  `sizeof(T{})`), and the finding says so. A template's body has no layout until a record made from it is laid out,
  and qb's headers make few: `tests/core/unit/build-contracts/abi-layout/instantiations.h`, included after them,
  makes the others with stub arguments -- a class template by a `sizeof` of one specialization, a partial
  specialization by arguments that select it, a member template, a member class by its own explicit instantiation
  (`template struct qb::batcher<int>::state;`, a private one too) --, and instantiates whole every specialization
  keyed by its stubs that has a virtual function (a compiler may instantiate a virtual member with its class, clang
  19 does: a stub that cannot serve it fails under every compiler). The census is the compiler's (review A4-F MAJOR
  1): the first compile of each mode dumps clang's AST of the declarations of `qb` after the layouts, and the run reads
  in it every body of the tree's headers that becomes a record only by instantiation -- a class template's
  definition, a partial specialization, a member template, a member class of one of these at any depth --, by the
  place of its definition, what it declares in that mode, and the complete records made from it (an instantiated
  record carries the place of the body it was made from). A body that declares a data member, a base, a virtual
  function or an alignment in some mode and of which no record is made in every mode it is defined in fails the
  entry, by its place, saying what to add; one that declares none of them in any mode needs no layout, by the
  compiler's facts; the bodies laid out are held to a floor; a specialization keyed by a stub with a virtual function
  that the header does not instantiate whole fails it; and the TU failing where the headers alone compile is said as
  the instantiation header's failure. The census by text it replaces and its list of the templates not laid out are
  gone: 89 of the 270 bodies of qb's headers had no layout (89 of 261 that become a record only by instantiation, 77
  of them holding storage), twenty widths planted in them passed both guards, and three class templates
  (`qb::string`, `qb::protocol::netstring`, `qb::internal::best_size`) were not read at all. The places
  in a key are normalised (`qb/io/async/../system/sys__socket.h`), so a header entered by another spelling in some
  modes is one place. Counted and listed, not compared: a record of another namespace that some modes only instantiate
  (21 on qb's tree: 19 of the standard library's traits and sequences, two of its closures). Several Apple architectures
  are compared one run each: the driver read the translation unit from stdin for the first one only. Before the headers,
  a planted fixture must come out named exactly, each record in the modes its conditional holds in by what the compiler
  predefines there (`-dM -E` of an empty unit, with the caller's flags and the mode's: a `-fno-inline` in a target's
  flags defines `__NO_INLINE__` at every level, and the conditional is then said not testable on this build, by name,
  never a broken
  compare -- review A4-F MINOR 3; a mode whose build-mode macros are not its own fails the run): for each of the three
  macros, of three conditionals on the optimizer's macros and of `NDEBUG` and `__OPTIMIZE__` together a member, a base,
  a virtual function, an alignment, an alias and an enumeration whose width the next member absorbs -- held by a member,
  a const member, a volatile member, an
  enumeration a typedef names, an unnamed one, one a local class holds and one held by a local class named as a
  structure of the global namespace --, one held through `std::atomic` whose signedness alone changes, an
  enumeration's underlying type and one widened by an enumerator, a template, a record and template specializations of
  one mode -- two a static selects, one whose other side every mode holds anyway, one with a member under the
  conditional and one with none --, records of another namespace held as a member, as a base, by nothing and
  instantiated with a fixture type, a local class, two local classes of one name of two layouts and two of one layout,
  and a lambda's capture; an alias and an enumeration selected through a constant derived from `NDEBUG`, as
  `qb::debug` is; and a member under `_DEBUG` and `DEBUG` together -- and the twins must not be named (a
  specialization a `static_assert` instantiates in every mode, an unnamed bit-field of an enumeration type), two
  closures one mode instantiates more of must be counted. A run under its floor, with a mode that does not compile or
  with an exclusion that excludes nothing fails, said, and `qb-core-test-unit-abi-layout-modes-refusals` (the script's
  `--self-test`) holds those refusals, an enumeration no probe names -- a function's, a local class's however the
  compiler prints its scope (`operator==`, `operator[]`, an operator of `*` or `&` and the conversions among the
  functions), a local class's named as a global structure, class or alias, or beside a structure that declares a
  namesake enumeration, a typedef-named one behind an alias of its local class's name, a specialization a probe's
  spelling stands in for, a stand-in still named at the last attempt --, one of an anonymous namespace and ones a
  typedef names `half` or `char8_t` probed, a builtin type no probe can spell, each price's way out, the census -- a
  body of each kind no record is made from,
  named by its place (one behind a comparison in a default argument, one of an inline namespace), passing laid out, a
  body whose storage one mode declares, a stub's polymorphic specialization not instantiated whole, an instantiation
  header that does not compile said as its own failure, a body of each storage fact (a data member, a base, a virtual
  function, an alignment), a body laid out in some modes only, a compiler whose AST dump crashes (said as the
  compiler's), the body floor --, an instantiation header that lays out a width a derived constant selects, a member
  the optimizer's level selects (named in the modes of that level), one `NDEBUG` and `__OPTIMIZE__` select together
  (named in release and Os), `-fno-inline` said not testable and the run passing, a compiler deaf to a mode's
  macros, never more compilers at once than the modes, and the control's failure under a compiler blind to the `-O`
  level, typedef-named
  enumerations, which print without `enum`, through an anonymous namespace, a lambda's call operator and an unnamed
  structure, a table of printed member types (a type printed `enum ...` through a scope no reader takes is one), qb's
  own `shared_task`, `ask_awaiter` and QUIC `io_handler` keyed by a function's types, a header entered by two
  spellings, the control's failure under a compiler blind to the macros and, on macOS, two architectures, on planted
  headers. Measured on macOS arm64 with the script this entry ships: 156 headers and the instantiation header in seven
  modes, 23 864 records compared, 1055 of `qb`, `nanolog`, `ska` and `uuids`, 245 probes of members (174 through
  `decltype`, 71 by a type's spelling) and 50 enumerations among them, 261 bodies of the headers' templates (148
  class templates, 31 partial specializations, 12 member templates, 70 member classes) of which 232 declare storage,
  all 232 laid out, none differs, no specialization of some modes only, with AppleClang 21 (Release); 148 headers,
  1026 records of theirs and 232 of 260 bodies with SSL, compression and QUIC off, 1055 and 232 with clang 22, clang
  23 and clang 22 over libstdc++ -- the floors are 974, 1026 less 5 %, and 220, 232 less 5 %. As many compilers run at
  once as the modes, never more than the machine's logical cores, and ctest reserves as many slots. A name is read past
  what clang prints around it: clang 23 prints a namespace the TU names `referenced` before its name and every
  declaration's linkage after it, and read as a name, the first made every qualified name wrong -- the lines to add,
  and the stubs, so that a stub's specialization not instantiated whole passed (qb's tree under clang 23, one taken out
  of the header: exit 0 before, named now); a self-test case holds it on every host, through a stand-in that prints the
  AST so. Apple clang 21's AST
  dumper crashes printing an unsatisfied requirement with a return-type constraint (`tcp::connector`'s
  `finalize_transport_connect`, which qbm-http instantiates; clang 22 and 23 do not): the layouts are then compiled
  without the dump and compared as ever -- a difference fails the run --, and a clean compare ends SKIPPED (exit 77,
  the registration's skip code), naming the compiler and its version, what it said, the last nodes printed and what
  runs the census (LLVM clang 22 or later, CI's Linux rows): never a pass without a census, never the headers' failure.
  Not seen, and said in the script: a vtable -- clang lays one out only for
  code generation, none under `-fsyntax-only`; for the five umbrella headers, 128 vtables under
  `-emit-llvm -femit-all-decls`, not every one, in 2.7 times the time --, so a virtual function added under a
  conditional to a class that already has one stays the text reader's (its rule 5) for qb's headers; a width a
  template's argument selects in a specialization that is not laid out; an enumeration held through a pointer, a
  reference or a heap container (`std::vector<E>`), by a static member or a function's parameter; an enumerator's
  value; a layout some modes add under a key of several records while keeping every one of the others'; a closure or a
  local class a mode selects from two places of a function. The vendored headers are read by this entry only: the text
  reader skips them. On GCC and MSVC both entries skip, saying why -- by the ABI: clang-cl and clang++ on an MSVC
  target skip too. `qb_add_abi_layout_test()` (`cmake/qbAbiLayout.cmake`) registers the entries and is the hook a qbm
  module calls for its own headers with its own target; it carries the configuration's `CMAKE_CXX_FLAGS_<CONFIG>` and
  writes the standard as CMake does. Its first runs found that the `DEBUG` mode did not compile at all (Fixed, below).
  `tcp::connector` declares the phase of its connect out of the class template,
  `qb::io::async::detail::connector_phase` (its private `sphase` names it): the member enumeration of a specialization
  keyed by a closure -- qbm-http's connector -- had no name a probe could spell; measured with qbm-http's headers,
  1126 records of `qb`/`nanolog`/`ska`/`uuids`, 88 enumerations, none differs (AppleClang 21, without the census; its
  census, under clang 22, lists the 55 of its 107 bodies holding storage that no record lays out yet).

- **`qb_add_build_contract()` (`cmake/qbBuildContract.cmake`): a compile-time refusal held by a ctest entry (Huly
  QB-1248).** The entry builds, on demand, a unit that must not compile, and passes when the build fails with one
  error, the `static_assert`'s message (`cmake/check_build_contract.cmake`, run with `cmake -P`): a unit that
  compiles, or one refused for another reason too, fails it. The output is read with its terminal colours removed --
  qb asks GCC and Clang for them off Windows, which Make and a forced Ninja keep -- and the nested build runs under
  `LANGUAGE=C`, so that GCC's diagnostics are read in English; an output whose severity the verdict cannot read fails,
  with the lines it printed. The same unit, a control definition set, is the target of the entry's name: built and
  linked with the suite, so that the contract's unit is otherwise sound, compiled without coverage instrumentation,
  and listed in the global property `QB_BUILD_CONTRACT_TARGETS`, which the coverage targets build -- never in
  `QB_TEST_TARGETS`. qb-io's five contracts hold `io_handler::extractSession()`'s refusals of a member
  `inactivity_timer_t` it cannot use (Changed below); qbm-http's two, its server sessions' reserved name. The verdict
  is held too, since no contract could tell a verdict that accepts what it must refuse:
  `qb-io-test-unit-build-contract-verdict` judges outputs planted in a languageless fixture, nothing compiled, every
  output planted judged and each held to its own text and to the verdict's reason. It fails when the verdict refuses
  the one error -- in GCC's form, coloured or not, MSVC's, beside a note and a source excerpt, ending with a
  backslash, built in the configuration it is asked (a multi-config fixture, where a Ninja 1.10 or newer runs) -- or
  accepts a unit that builds, a second error (a plain one, one after a line holding a square bracket, a lone `]` or
  GCC's `[with T = int]`, a `fatal error`, `operator|`, GCC's `sorry, unimplemented`, one that starts its line, one
  after a note ending with a backslash), another reason (the message only in a note or a source excerpt beside
  another error), a failure that printed no error line, a warning, or a severity word in a language it does not
  read.

### Changed

- **A TLS failure is told in `event::disconnected`, never a clean end (Huly QB-1284, review X-SEAMS-J).** Five ends of a
  TLS connection read as the peer's clean close -- reason 0, no error --, as in 3.3.0: a handshake that FAILED (a
  certificate the client refused, measured in eight shapes: output queued or not, any error an earlier call left); a
  FATAL alert the peer sent; a record the client refuses; a stream that ended WITHOUT the peer's `close_notify` -- its
  FIN alone, mid-stream or before its first octet --; and a read or a write OpenSSL failed with no system error set. The
  TLS socket took every `SSL_read()` of 0 for the peer's `close_notify` without asking `SSL_get_error()`, and its other
  arms returned with the error a successful system call left, 0 (review XH-A, F1: `SSL_RECEIVED_SHUTDOWN` does not tell
  a fatal alert from a `close_notify`). Each is now told, at the read or the write that meets it: `error_code` in a
  category of its own and OpenSSL's reason in `message`, on Boost.Asio's precedent, its names kept
  (`boost::asio::ssl::error`). OpenSSL's first queued error -- the cause -- in `qb::io::ssl::error::get_ssl_category()`,
  "qb.ssl": "certificate verify failed: self-signed certificate", "tls alert bad record mac", "bad decrypt" (OpenSSL
  4.1.0). A stream cut: `qb::io::ssl::error::stream_truncated` in "qb.ssl.stream", "unexpected eof while reading"
  (`SSL_R_UNEXPECTED_EOF_WHILE_READING`). An `SSL_ERROR_SYSCALL` with no system error set: what OpenSSL queued, a system
  error as itself, else `qb::io::ssl::error::unspecified_system_error`. The header is `<qb/io/tcp/ssl/error.h>`, with no
  OpenSSL in it: the two categories are qb-io's own objects, defined in every build. What an application sees that it
  did not: an ERROR at the end of a connection whose peer closed without `close_notify` -- a server that cuts its
  stream, or closes "at once" --, a truncation it may tolerate where its own framing says the message is whole. qb-io
  tells it; the protocol decides: OpenSSL 3 reports it an error unless the application sets
  `SSL_OP_IGNORE_UNEXPECTED_EOF`, as curl and nginx do, and RFC 9112 section 9.8 makes a close-delimited HTTP response
  complete only after a closure alert. An application that sets that option on its context gets the clean end it asked
  for. Unchanged: the peer's `close_notify` is the one clean end (`SSL_ERROR_ZERO_RETURN`), a reset tells its system
  error, and a write refused after this side's `close_notify` tells EPIPE (WSAESHUTDOWN on Windows). How: the TLS socket
  records the failure in the call that met it (`tcp::ssl::socket::tls_failure()`, `tls_failure_message()`; failure paths
  alone) and leaves the system error at `qb::io::ssl::error::failure_marker` -- EPROTO; on Windows the C runtime's 134,
  which no Winsock call answers --, never 0 nor a would-block. The three async bases keep it where they keep a call's
  own error -- a read that failed with no reason and its protocol ok, a write the socket refused --, and
  `detail::disconnected_of()` tells the transport's failure there alone: never for a lingering close or an end a reason
  made. A plain transport records nothing, and its event is built as before. `tls-close-notify` holds it under kqueue,
  select and poll, over TLS 1.3 and TLS 1.2 where the peer ends the stream:
  `AHandshakeThatFailsIsToldWhatFailedItNeverACleanEnd`, `AStreamCutWithoutThePeersCloseNotifyIsToldATruncation`,
  `APeersFatalAlertIsToldTheAlertNeverACleanEnd`, `ARecordTheClientCannotDecryptIsToldOpenSslsError`,
  `AWriteThatFailsWithAnErrorOfOpenSslsOwnIsToldThatError` and
  `AWriteOrAReadThatFailsWithNoSystemErrorIsToldAnErrorNeverACleanEnd`, each red over 7168fecb's library (a clean end;
  EPIPE for the write); and, green there as here, `APeersCloseNotifyThenItsFinIsTheOneCleanEnd`,
  `APeersResetIsToldItsSystemError`, `AStreamCutWithIgnoreUnexpectedEofSetIsTheCleanEndItAskedFor` and
  `ALingeringSessionThatMeetsATlsFailureIsToldNoFailure` (a FIN alone, or a refused record, met in a linger: the failure
  recorded, told nowhere). Of the modules, read and not changed: qbm-http's HTTP/1.1 client completes a close-delimited
  response on reason 0 alone, and its sessions forward the reason alone; qbm-redis
  takes its cause from the reason.

- **A datagram to an AF_UNIX destination whose queue is full is dropped at that refusal, and counted (Huly
  QB-1284).** Before, the send was retried until the destination read -- at a full core, ahead of every other datagram
  the object had to send, a peer that never reads stalling it for good. A full queue is now that destination's alone:
  the datagram is retired (`transport::udp::dropped_writes()`), and the queue goes on. Linux holds
  `net.unix.max_dgram_qlen` + 1 datagrams at a socket that is not connected to the sender -- 11 in a namespace left at
  the default, 513 where systemd raised it --, macOS 4096 octets (`net.local.dgram.recvspace`): a burst past that to a
  peer that has not read loses the rest, as a UDP peer does. On Linux a socket connected to its peer waits for it -- the
  kernel wakes the sender as that peer reads --, so a one-to-one sender made from a connected `io::socket` loses
  nothing; on macOS it drops there too, since XNU reports such a socket writable while it refuses every send (measured:
  a wait would spin a core). And the sender's own send buffer full is waited for, without spinning, whoever the datagram
  is for. Linux answers the three with the same would-block: whose refusal it was is told by its answer to one more
  send, made at once and never waited for -- a refusal that no longer holds sends the datagram, so a peer that reads,
  however slowly, loses nothing to the sender's own buffer; and a name is a name, an abstract one included, and a
  path whatever length it is bound or sent with. What its peers have not read stays charged to the sender: a peer
  connected to the object, which has no queue limit, can hold that buffer whole, as can any peer where
  `net.unix.max_dgram_qlen` is raised -- every send is then refused, and the datagram kept. Linux reports the socket
  writable again, and wakes it, only once its peers have read down to a QUARTER of that buffer; so an async object
  tries a kept datagram again by itself, at a bounded rate: 1 ms after it was kept, the wait doubled each time it is
  kept again, 50 ms at most -- twenty tries a second for as long as it stays kept and nothing is published, each of them
  two system calls while the buffer is still full (what is charged to the socket is read before anything is written),
  three when the datagram leaves, seven when the peer the socket is connected to refuses it again -- and under io_uring
  one try more at the next iteration, for the writability Linux wakes the socket with as the refused send's buffer is
  freed, which io_uring's one-shot poll reports where epoll asks the socket again and does not (measured on the six
  Linux rows of the `cmake` lane: one writability reported after each refused send, `poll(POLLOUT)` 0 at the report,
  none after a send made from that report; nine writes in the 200 ms a case watches under epoll, at 0, 1, 3, 7, 16, 33,
  65, 116 and 167 ms, sixteen under io_uring, each try followed by one more an iteration later). It
  leaves within 50 ms of the room its peers make, however little they read, and the waits begin at 1 ms again for the
  datagram behind it. A publication is not held to that rate, by design: made outside the dispatch of a message, it
  has the kept datagram tried at the loop's next iteration -- three system calls while the buffer is still full, five
  when the connected peer refuses it again, both measured --, so an object that publishes at every iteration while a
  datagram stays kept pays that at every iteration; a publish the transport refuses whole asks for nothing. What is
  published meanwhile queues up to `max_write_buffer_size()` (200 MB by default): the datagram that queue has no room
  for is refused -- `transport::udp::publish_to()` and `out() << x` answer `EMSGSIZE` --, and an async object's own
  `publish(x)` / `object << x` ends the object for it with `buffer_overflow` (see Fixed). A datagram with
  NO destination, which a connected socket sends to its peer, is not tried later: it waits for a writability, which
  comes for a peer that reads when everything charged to the socket is that peer's -- a socket that also sends to
  other sockets by name, one of which leaves more than a quarter of the buffer unread, names its peer to have it
  tried.

- **`io_handler::extractSession()` refuses at compile time a session with a member `inactivity_timer_t` it cannot use
  (Huly QB-1248).** The name is the one `extractSession()` reads for the inactivity timer it stops (Fixed: "A session
  whose transport was extracted is no longer dispatched, nor timed out"). A session type with a member of that name
  other than a public type naming a public base that is a `with_timeout` (`use<T>::timeout`), or has exactly one as a
  base -- a private alias (in a session that befriends its `io_handler` too), a data member, a function, an alias
  template, a name inherited from two bases, a private one hiding a public one, one naming the session itself (no
  base: its own `use<T>::timeout` is found by its type), a type the session only converts to, a base that is no
  `with_timeout` and has none -- no longer compiles where it is extracted: ignored, the extraction stopped the
  session's own timer, or none; reached through a conversion, or through a base's own `setTimeout()`, another timer
  was stopped in place of the inactivity timer. The named timer is stopped through its `with_timeout`; an alias of a
  reference to the base counts as the base. A refused name prints the `static_assert`'s message as its only error. A
  final session cannot be probed: only a public member type of that name is seen there (refused unless it names a
  usable public base), and any other member of that name is ignored. A session whose destructor is `final` is declared
  `final` itself to be extracted (its destructor's `final` is then redundant): the probe derives from it.
- **A TLS connection this side ends sends `close_notify` before the FIN, and never waits for the peer's: an OpenSSL
  peer reads a clean end of stream where it read an unexpected EOF (Huly QB-1270).** TLS has its own end of stream,
  and until now qb sent none: a browser, curl, nginx or any OpenSSL 3 program that read a connection qb had ended got
  `SSL_ERROR_SSL` with `SSL_R_UNEXPECTED_EOF_WHILE_READING` -- a stream it cannot tell from a truncated one, which
  matters for a body the end of the connection delimits. It now reads this side's last bytes, then
  `SSL_ERROR_ZERO_RETURN`, then the FIN (measured against a raw OpenSSL peer, client and server, OpenSSL 3.5.7 on
  Linux, 3.6.3 on Windows, 3.5.9 and 4.1.0 on macOS, TLS 1.3 and 1.2). It is visible on the wire: one alert record more per connection.
  Where it is sent: a standalone object's `dispose()` after its `disconnect()`, `disconnect_now()`, a framing error
  or the end of `close_after_deliver()`, while the transport still owns the descriptor, which then goes to the loop
  -- or is closed at once, with `set_linger(zero)` or after a size guard: the bound decides how long the peer is
  waited for, not whether the stream is ended properly; a server session's `disconnect()`; a session's lingering
  `close_after_deliver()`, after the delivered bytes and before the half-close -- the peer's own `close_notify` then
  ends that linger as its EOF does; a session that closes at once and the destructor of a stream still connected
  that has nothing left to write, from `ssl::socket::disconnect()`; a direct `ssl::socket::disconnect()`.
  Where it is not: before the handshake completed; after a fatal TLS error -- a peer's bare EOF is one for OpenSSL 3 and 4;
  after a reset -- a socket error, after which OpenSSL forbids `SSL_shutdown()`: `ssl::socket::read()` and `write()`
  record this side's end when they meet one -- with OpenSSL 4, which ends the session itself there, OpenSSL's state
  holds it --, and nothing more is written into that connection (measured: no write attempted by a client, a session
  or a bare socket whose peer reset the connection, no SIGPIPE raised, with OpenSSL 3 and 4); and when
  the connection ends with output still queued, whoever ended it -- that output is dropped, as
  before, so the stream is cut, and an alert would tell the peer that a truncated reply is whole. Such a peer reads
  the unexpected EOF it read before. What is queued is read before
  `on(event::disconnected&&)` runs and again after it, and the stream is judged before it: a hook that empties the
  queue, as a reconnecting client does with the bytes of a dead connection, or that closes the transport itself,
  does not make a cut stream whole. A stream closed or destroyed with output still queued and never disposed -- a
  client destroyed while connected, a server destroyed with its sessions, an explicit `stream::close()` -- is cut the
  same way (`stream<>` and `ostream<>` end the session quietly before they drop it), and a session extracted with
  output still queued (`io_handler::extractSession()`) leaves a stream that goes on under its next owner and ends
  without the alert (`ssl::socket::mark_cut()`).
  The peer's own `close_notify` is answered: each side sends its alert before it closes its sending direction,
  whoever was first (RFC 8446 6.1). A connection whose peer ended the TLS session with its alert gets this side's own
  before the close, once and without blocking, when nothing queued is dropped: a peer that sends its alert and then
  waits for this side's reads a clean end where it read an unexpected EOF; one that closed right after its alert has
  left, and the answer is one write nobody reads -- no signal, no error reported, the session still resumable.
  It never holds a close: one `SSL_shutdown()` call, on a socket made non-blocking for it; a socket that cannot take
  the alert (a full send buffer, a record OpenSSL could not write whole) is closed without it, and nothing is left in
  the thread's OpenSSL error queue. The loop still reads the descriptor raw after the alert: what the peer answers,
  its own `close_notify` included, is dropped as bytes, and its EOF ends the close at once.
  After its alert a TLS stream takes no more output. A session whose lingering `close_after_deliver()` has begun and
  is published to again -- a broadcast that reaches it, a late reply -- fails that write and is released at once, as
  before; `ssl::socket::write()` reports it as the error of a write after a shutdown, never as a would-block an
  earlier call left behind. What qb-io cannot know is what the application still meant to send: to abandon a message
  half-way, call `transport().quiet_shutdown()` before `disconnect()`.
  The client `SSL` object is no longer put in OpenSSL's quiet-shutdown mode at connect; an `SSL` handle or a context
  of yours that sets it keeps it, and sends no alert. Kernel TLS is not enabled by qb: with it the loop would not read
  the descriptor raw, so close such a connection at once (`set_linger(qb::duration::zero())`).
  A direct `disconnect()` is still a TCP shutdown in both directions: with input unread it is a reset on Windows,
  which destroys what the peer has not read yet, the alert included.
  Instructions (callgrind, g++ 14, the difference method; nothing timed): a round trip of a TLS client and its session
  is level -- 28 152.1 against 28 152.1, 3 333.0 of them in qb's own code on both sides -- and so is a plain TCP round
  trip (2 216.3 on the base, 2 216.1 now, the median of three rounds each); a TLS stream object made and destroyed
  costs 21 instructions more (its session's end recorded, its queue judged), a plain one none. The close pays for the
  alerts, each sealed by the side that sends it and read by the other: a TLS connection its client ends, its server
  answering, costs 41 235 where it cost 31 138, the whole close of both ends in one process 43 023 where it cost
  32 969, a session's lingering close, its client answering, 47 379 where it cost 37 923 -- qb's own code in them
  2 770, 3 801 and 4 709 where it was 2 465, 3 496 and 4 503; a plain TCP connection opened, used and closed costs
  7 679 against 7 669, inside the runs' ranges.
- **A standalone qb-io stream object that ends its own connection gives its descriptor to its thread's loop, which
  closes it after the peer: its `transport().is_open()` is false from `dispose()` on, and `set_linger()` bounds that
  close (Huly QB-1270).** So does a server session that ends its own connection with nothing left to write. What a
  program can observe, point by point (the defect this replaces is under Fixed; an acceptor and a datagram object keep
  their socket, and a session that is not handed over keeps its transport until it is destroyed).
  `on(event::disconnected&&)` and `on(event::dispose&&)` run when they ran: in the pass that tears the connection
  down. Inside `on(event::dispose&&)`, after a connection the object ended itself, the transport is closed -- no
  handle, no peer endpoint -- as it always was after a connection the peer ended; in 3.3 it was the half-closed
  socket. Read the peer in `on(event::disconnected&&)`. A server's `disconnected(id)` override that looks a session up
  finds the same for a session whose descriptor went to the loop.
  `set_linger()` is no longer a server-session knob alone. For a standalone object it is how long the loop keeps the
  descriptor after `dispose()`, waiting for the peer to close: 2 s by default; zero or less closes inside `dispose()`,
  a reset if the peer's bytes are unread -- and right after a TLS 1.3 handshake the server's session tickets are, until
  a dispatch reads them: a client that wants its FIN reads once first, or keeps a non-zero linger (`input<>` and
  `output<>` carry no bound of their own: 2 s). The linger does nothing for the two other closes at once: a size guard
  closes at once whatever it is -- after `buffer_overflow`, a write, read once first; after `message_too_large` the
  rest of the oversized message is unread, and that close resets whatever the client does --, and so does a client
  destroyed while connected (`disconnect()` it and let the loop run a pass before it dies). Its
  `close_after_deliver()` ends the same way once its output is delivered -- no server keeps it for a linger of its
  own -- so that close is the loop's too and takes the 16 MiB below: a peer that never stops writing is cut there,
  not at `linger()` (`CloseAfterPeer.AStandaloneObjectsCloseAfterDeliverIsCutAtTheByteBudgetNotAtItsLinger`). For a session it
  still bounds the linger of `close_after_deliver()`, which is unchanged and bounded in time alone -- it is the call
  that lets a peer that is still sending read the reply -- and it now also bounds the loop's close after a
  `disconnect()`, or a framing error, that found everything written. `disconnect()` stays the abort: the session is
  released at the next dispatch, what it had queued is dropped with it and its socket closed at once (an error reply
  behind output the peer has not taken is not delivered: the bound on resources wins over delivery there).
  A program that blocks in `async::run()` until its loop is empty returns when its last closing socket is gone: at
  once when the peer closes on the EOF or `linger()` is zero, `linger()` later against a peer that stays silent
  (2 s with the default). An engine never waits: its cores stop and
  their sockets close with them -- a core now clears its loop once more when its last actor is destroyed, so what an
  actor's destructor left there -- a closing socket, a timer, a deferred callback, a watcher -- goes with the core
  under `start(false)` too, where it stayed in the caller's loop; a coroutine such a destructor queued is destroyed
  first, never run. The bound
  runs on the loop: a thread that stops running its loop keeps the descriptor until the loop runs a pass, is cleared
  or the thread ends.
  A connection qb-io's own size guards end (`message_too_large`, `buffer_overflow`), or that is disconnected with one
  of those reasons, is closed at once -- a client's in `dispose()`, a session's with the session, as before: nothing
  was said that a reset could destroy, and reading the peer for the bound would serve the flood the guard refused.
  Two limits a program cannot set: a loop holds at most 64 closing sockets -- one more closes the oldest at once --
  and reads about 16 MiB of each (the count is checked after each pass of up to 64 KiB) before it closes it at once
  -- what a peer may have had on its way when it reads the EOF: the two socket buffers; measured, a budget of 1 MiB
  resets a peer that had only filled the pipe and stopped.
  When the system refuses a descriptor to a TCP connect or an `accept()` (`EMFILE`, `ENFILE`), the thread's closing
  sockets are closed at once, oldest first, and the call is made again -- an `accept()` only where the refused
  connection is still in the backlog (Linux; Windows is treated alike, its descriptor limit out of a test's reach):
  macOS has taken it off the queue and closed it by then, so there the failure is returned as it came, and the next
  connection finds the descriptors.
  Unchanged: an object destroyed while still connected closes at once; an acceptor keeps its listening socket and its
  port; a datagram object that ended itself keeps its socket; a session that lingered through `close_after_deliver()` is closed when
  that linger ends, with no second wait. A TLS connection also tells its peer that it ends: the entry above.
  The examples corpus runs as it did (107 programs on Linux, 106 on Windows, each judged on its ending and its
  printed lines; no program's wall time moved by more than two runs of one tree differ by). Instructions per unit
  (callgrind, g++ 14, the difference method; nothing timed): the read and write path of a loopback echo is level; a
  connect and an own-ended close whose peer closes on the EOF costs about 2 000 instructions more (5 752 to 7 751),
  one whose peer had already closed about 280, a server-session churn about 1 600 (10 419 to 12 032), and an engine
  built and torn down about 130 (0.04 % of one that spawns a hundred coroutines).
- **A channel's plain `send` / `recv` awaiters keep their ready and resume inlined whatever the unit's inlining budget
  (Huly QB-1225).** `send_awaiter::await_ready` / `await_resume` and `recv_awaiter::await_ready` / `await_resume` carry
  `QB_GNU_ALWAYS_INLINE`, a new macro of `qb/utility/branch_hints.h` beside `QB_MSVC_FORCEINLINE`: `[[gnu::always_inline]]
  inline` under GCC and Clang, plain `inline` on MSVC, which inlines them on its own and refuses `__forceinline` into a
  coroutine (C4714). Why: g++ spends one `inline-unit-growth` budget per translation unit, and a unit that also
  instantiates the timed awaiters (`recv_for`, `send_for`, `select`) ran out of it on the four small members every message
  passes through -- `recv_awaiter::await_ready`, most of `recv_awaiter::await_resume` and the throw half of
  `send_awaiter::await_resume` out of line, called from every coroutine of the unit. Measured on g++ 14 (x86-64, TITAN,
  PERF-REPORT-T6PRE.md) in the 8-cell bench unit of before `e84d2853`: 477 179 -> 422 089 instructions per
  `BM_Channel_SendRecv/2048` iteration (-11.5 %, -27 a message), 4.0 to 5.1 % faster at 64, 512 and 2 048 messages in two
  alignment families with the four out-of-line instances gone from the unit's object; the pipeline-only unit, where they
  were inlined already, reads 430 065 -> 423 741 instructions and -0.6 to -0.8 % (no loss); the bench binaries' `.text`
  moves by +792 and -348 bytes, `libqb-io` not at all. MSVC's code is unchanged by the macro. clang 19 and LLVM clang 22
  accept the attribute on the class-template members without a diagnostic under `-Wall -Wextra -Wpedantic -Werror`.
- **`qb::allocator::base_pipe::allocate_back()` keeps only its fast path inline (Huly QB-1283).** The room-after-the-end
  case -- `_end += n` -- is all that is inline; compacting (`reorder()`) and growing are `allocate_back_slow()`, out of
  line and cold. Why: whole, the function's size decided whether a caller inlined it, and the caller's budget moved
  under it -- once the protocols' `onMessage()` lost its `noexcept` (the entry on handlers that throw, below), g++ 13.3
  stopped inlining one of the two appends of a session's `*this << text << end`: 1 024 001 -> 2 048 002 calls of the
  out-of-line copy per 2 000 iterations of `BM_Tcp_LoopbackEcho/batch:512`, +12 290 instructions per iteration
  (+2.56 %). Counted (callgrind, the difference method, nothing timed; the CI's g++ 13.3 with its hardening flags, and
  g++ 14), the lot that ships against its base -- `BM_Framing_ReadFrameDrain` 1024/256 and 64/16, the echo, the JSON
  session at 512: -0.69 / -2.83 / -4.49 / -1.03 % on g++ 13.3, -0.17 / -0.59 / -1.80 / -0.95 % on g++ 14; the split
  alone on the base reads -0.69 / -2.81 / -4.92 % (g++ 13.3) and -0.17 / -0.59 / -1.69 % (g++ 14). What the handlers'
  entry costs on its own, on a split pipe: nothing on the framing cells, -0.12 % on the echo with g++ 14 and +0.45 %
  with g++ 13.3 -- five instructions per message in `basic_text<..., std::string>::onMessage()`, whose frame owns the
  message's string across a call that may now throw (the same 245 -> 252 instructions, its registers allocated
  around the cleanup).
- **`qb::allocator::pipe` grows a null pipe to its initial size, not twice it (Huly QB-1248).** From the null state
  -- a moved-from pipe, and every copy, whose constructor starts from null -- `allocate_back()`'s slow path doubled
  `_factor` before it computed the first capacity, so the first write took 8192 elements where a default-constructed
  pipe holds 4096: a copy of a pipe of up to 4096 elements took 8192, and so did every chunked body qbm-http's
  HTTP/1.1 parser read on a kept connection, into a buffer it moves into each message (8440 bytes a chunked request
  of five octets, 4344 now). The first step is the initial size now; past it the loop doubles as before, and the fast
  path and the eager default constructor are unchanged. A null pipe filled in steps past 4096 elements reallocates
  once more on the way (4096, then 8192, copying what it holds, at most 4096 elements), as a default-constructed pipe
  always did.

- **An icase map folds a key the caller gives up where it is, instead of copying it first (Huly QB-1216).**
  `qb::string_to_lower::convert()` had overloads for a string literal, a `const std::string &` and a `std::string_view`, so
  `emplace()`, `try_emplace()` and `operator[]` given an rvalue `std::string` copied it, folded the copy and dropped the
  original -- one allocation a key past the small-string capacity (three a browser's HTTP/2 request in qbm-http). An
  insert now folds such a key where the caller holds it and moves it into the map as it is: no string is built. The
  fold is the new `string_to_lower::fold_in_place()`, which writes only the bytes a fold changes: a key already
  lowercase (the name of a query parameter, of an HTTP/2 header) reaches the map unwritten. Folded whole into a string
  returned by value, as it was on the development branch until then, the string object was reloaded whole right behind
  the fold's narrower stores into its small-string buffer -- a load no store can forward, which waits for the store
  buffer to drain -- and with MSVC 19.51, whose move constructor is that load, 32 bytes wide, a short key moved into a
  map cost more than the copy it saved (Huly QB-1248, on the uri's query map with its other change:
  `BM_Uri_ParseQueryHeavy` 2 831 -> 2 502 ns at sixteen keys and 11 793 -> 10 139 ns at sixty-four on an i9-12900K,
  where 3.3.0 reads 2 549 and 10 521; g++ 14 runs 29 359 -> 28 731 instructions and 1 543 -> 1 483 ns for the sixteen).
  What a caller can see: a `std::string` passed as a non-const rvalue is given up, inserted or not. A key the map did
  not hold is moved into it. A key it already holds stays with the caller of `try_emplace()` or `operator[]`, not moved
  from but FOLDED -- the fold comes before the map can say whether it holds the key, and a lookup first would cost every
  new key a second one -- and `emplace()` leaves it as the base map's `emplace` leaves an argument it does not insert
  (`qb::unordered_map` only reads it). Until 3.3 such a key was copied and left as it was; an lvalue, a const string, a
  view and a literal still are. A trait of your own gets the same path by offering
  `static void fold_in_place(char *, std::size_t)`; without it the map converts every key, as before.
  `string_to_lower::convert()` itself gains a `std::string &&` overload for a direct caller: the folded text in the
  buffer the argument brought, no allocation, returned as a string of its own like every other overload's result -- a
  reference bound to it outlives the argument, as it did when the const overload served an rvalue -- and the argument
  is left moved from, where that overload left it intact.
  A lookup never consumes its key: the converting branch of a lookup (a base map without heterogeneous lookup; neither
  shipped alias takes it) converts a const view of the key. Measured with qbm-http's HTTP/2 server moving the name (its own
  commit): 3 allocations and ~620 instructions fewer a request; on its own over the shipped request path it reads +4.4..6.0 %
  on g++ (more of the request's small allocations take glibc's slow path while two 4 KiB bodies keep `malloc_consolidate()`
  running), and with qbm-http's lazy body (QB-1216) it reads 0.2..2.2 % faster on g++ and 4.0 % faster on MSVC 19.51.

- **`uri::decode()` and `uri::encode()` build their result once, and a query's keys and values are decoded where they
  stay (Huly QB-1248).** `decode(std::string_view)` and `encode(std::string_view)` grew their result one `push_back()`
  an octet -- a capacity test, a length store and a terminator each -- and told one octet from another by a chain of
  comparisons. `decode()` now sizes its result to its source (a decoded text is never longer), writes it through a
  pointer, reads the two digits of a `%XX` in the class's hexadecimal table and cuts the string to what it wrote;
  `encode()` counts the octets it escapes in a first pass, one table lookup an octet, and allocates exactly what it
  writes -- its result was reserved at three times its source and kept that capacity (a 1 000-octet text with nothing
  to escape held 3 000). The query reader assigned each decoded key and value from a temporary; each is now built by
  `decode()` in the string it stays in. What the three return is unchanged, octet for octet: `unit/core/uri-parse`
  holds `decode()` to the rule for the 299 593 texts of up to six octets over an alphabet of every kind the rule tells
  apart, for the 65 536 pairs of octets after a `%` and across the small-string boundary, and `encode()` for each of
  the 256 octets and the 37 449 texts of up to five. Measured on an i9-12900K in interleaved rounds, before -> after.
  MSVC 19.51: `BM_Uri_Decode/1024` 1 404 -> 748 ns, `BM_Uri_Encode/1024` 1 679 -> 976, `BM_Uri_ParseQueryHeavy` 2 499
  -> 1 841 at sixteen keys and 10 073 -> 7 796 at sixty-four, `BM_Uri_ParseCommon/case:1` 678 -> 544, `case:0`
  278 -> 270. g++ 14: `BM_Uri_Decode/1024` 1 315 -> 578 ns and 35 295 -> 15 691 instructions, `BM_Uri_ParseQueryHeavy`
  at sixteen keys 1 452 -> 1 205 ns and 28 731 -> 23 884, `BM_Uri_Encode/1024` 35 452 -> 18 545 instructions. g++ 13.3,
  the benchmarks lane's compiler: `BM_Uri_Decode/1024` 1 363 -> 583 ns, `BM_Uri_ParseQueryHeavy` at sixteen keys
  1 525 -> 1 180.
  Three things the measurements found on the way. The loop of `decode()` holds nothing that can throw, so its code no
  longer depends on the function's exception specification: under g++ 13.3 the 1 024-octet cell had gone from 34 571
  to 36 145 instructions, +3.9 % in time, when `decode()` stopped being `noexcept` (below), which neither g++ 14 nor
  MSVC showed; it runs 15 694. Written through a pointer but still assigned from a temporary, a one-octet key cost
  MSVC 5 % more than before (`BM_Uri_ParseCommon/case:0` 278 -> 292 ns): the string object was reloaded whole right
  behind the narrow stores of its octets, the load of QB-1216 above, once a key and once a value. And an instruction
  count is not a time: a first form of `encode()` that classified each octet twice by the chain of comparisons ran a
  quarter fewer instructions and 41 % longer under g++ 14, two passes of data-dependent branches where there was one;
  the table has none in its first pass.

- **`qb::deadline` is an instant of the monotonic clock (Huly QB-1199).** Its `at_ns` held a date -- nanoseconds since
  the Unix epoch, built from `ctx.time()`, the core's sample of the wall clock -- so a step of the time of day spent or
  extended a chain's budget: 120 s forward, a 60 s budget read 0 left 1 ms in and `ask_by` failed without sending; 30 s
  back, a 200 ms budget read 29.9 s left 300 ms in. `at_ns` now counts `qb::mono_now()`'s nanoseconds since its epoch,
  and `deadline_in`, `remaining` and `ask_by` read that clock as the core samples it -- once per pass, on the pass's
  first call, as `ctx.time()` sampled the date -- so `remaining` right after `deadline_in` still reads the budget
  exactly, and an `ask_by` of a fresh deadline costs what it did (read on each call instead, it cost two clock
  reads where the base made at most one a pass: +14 ns, 12.6 %, on an Apple M4). On Linux a deadline no longer counts a system suspend, as no loop timer does.
  `qb::deadline_at(qb::mono_time)` is new: the typed way to build one from an instant, `mono_time::max()` a deadline
  never met. `deadline{0}` is still already spent. **A hand-built `at_ns` must change:** a value made from a date --
  `qb::unix_nanos(qb::wall_now()) + d`, `ctx.time() + d` -- now lies decades ahead of the monotonic clock and never
  expires; write `qb::deadline_in(ctx, d)` or `qb::deadline_at(qb::mono_now() + d)`. A debug build asserts when an
  `at_ns` is within ten years of the time of day, wherever a deadline comes in from outside -- built from an instant
  (`deadline_at`) or read (`remaining`, so `ask_by`) -- which catches one filled in by hand, "+2 years" from the date
  included; no monotonic deadline comes near the date (the band would take a budget of about 47 to 67 years less the
  uptime), and the two "no deadline" spellings, `deadline_in(ctx, qb::duration::max())` and
  `deadline_at(qb::mono_time::max())`, land centuries past it (a host whose clock was never set -- before 2001 -- checks
  nothing). A release build compiles the check out. **A deadline no longer travels:** it is an instant of this boot's
  monotonic clock, read as decades ahead or long past by another process, another host, or this one after a reboot --
  send what is left (`qb::remaining(dl, ctx)`) and rebuild it there with `deadline_in`. `remaining()` of a deadline more
  than `qb::duration::max()` ahead (`deadline{UINT64_MAX}`) now reads `duration::max()`: it wrapped negative, and
  `ask_by` failed at once.
- **`ask_guarded` and `rate_limiter::acquire(ctx)` drive their breaker and limiter on the monotonic clock (Huly
  QB-1199).** They passed `ctx.time()`, the wall clock, as `now_ns`: a step back stopped a limiter's refill until the
  time of day caught up (a token due in 50 ms not granted in 2 s after 30 s back), a step forward refilled it at once (a
  token due in 10 s granted 1 ms after 120 s forward), and a breaker open for 60 s admitted a half-open trial 1 ms after
  a step either way -- back, `now - opened_at` wrapped. They now pass `qb::mono_now()`'s nanoseconds, read at the call
  -- not the core's sample of the pass that `qb::deadline` reads, which is older than a reading taken later in that
  pass: a breaker also driven by hand would see its clock go back. `now_ns` is documented as a reading of a monotonic
  clock, the same one for every call on one breaker or limiter; a breaker given an older reading no longer wraps (Huly
  QB-1237, under Fixed). On Linux a cooldown or a refill no longer counts a system suspend. **Code that also drives
  one by hand must pass that clock:**
  `std::chrono::duration_cast<std::chrono::nanoseconds>(qb::mono_now().time_since_epoch()).count()`, not `ctx.time()`:
  mixed, the cooldown and the refill compare a date with an uptime. `rate_limiter` itself is unchanged, and
  `CircuitBreaker` changes only by QB-1237 and QB-1264.
- **The select registration takes a node the caller owns: `channel<T>::register_select_waiter(select_entry
  &entry, channel_select_state &state, size_t idx)`, with `unregister_select_waiter(select_entry &entry)
  noexcept` as its counterpart (Huly QB-273).** The registration took a `std::shared_ptr<channel_select_state>`
  and had none. The node (`channel<T>::select_entry`) and the state are the caller's, and neither may move or
  die while the node is linked into the channel's list: retract it with `unregister_select_waiter` -- or let
  `close()` drop it -- before either goes, copy `liveness()` before registering, and never touch the channel
  once the token reads false. A state already resolved is not linked. Registering a node still linked, or
  retracting one from a channel that does not hold it, is asserted in a debug build. A caller of the old
  signature stops compiling; the registration was never meant to be called outside the select awaiters, and
  the test that did (`channel-sync-ops`) is converted.

- **The ask registry is constant-initialised and its warm path inlined again: on MSVC the request/reply
  machinery costs 18.5 ns over a bare push/reply, below the 19.8 ns of 3.2.1 (Huly QB-1114).**
  The per-slot table of QB-1104 carried a `std::map` and `unique_ptr` members, so its `thread_local` was
  dynamically initialised: MSVC tested a TLS guard on each of the three registry trips an ask makes (take,
  release, deliver), and the bodies of `take` and `release` had grown past its inlining budget, so each
  became a call with a seven-register prologue; `ask_deliver` grew from 47 to 99 instructions. The table
  now has only constant members (`constinit`), its directories are raw pointers allocated on the cold path,
  the warm path -- the owner's FIFO on the current core, one compare, the band test, a page load, a pop or
  a push -- is inline in `ask_take` and `ask_unregister` (the push resolves nothing since QB-1171, below: it
  goes into the FIFO the slot recorded at the take), and everything rare (another core, a slot's first
  ask, a new page, a grown table, an exhausted generation) is out of line. Nothing of the contract moves:
  entries stay with their actor slot across reuse, record the exact incarnation that last held them,
  generations retire instead of wrapping, late responses are still consumed as obsolete, self-asks still
  work. Measured on an i9-12900K (MSVC 19.51, `/arch:AVX2`, 3 physical copies a side, seeded order,
  4 rounds, bootstrap 95 %) against the released 3.3.0: `qb-vs-others` probe `ask-ask` 47.0 -> 44.3 ns
  (`ask-push` level at 25.8 ns), `Ask_RoundTrip_SameCore` -1.4 %, `Ask_Scatter<Any>/8` -4.4 %,
  `Ask_Scatter<All>/8` -1.1 %, ping-pong latency and dispatch probes level. On g++ 14 (WSL2, both sides
  built with `-falign-functions/-loops/-jumps=64`) every ask cell and probe is level: GCC inlined `take`
  and `release` already and pays no TLS guard, so the 3.0 ns the 3.3.0 registry costs over 3.2.1 on that
  compiler (12.9 -> 15.9 ns of ask machinery over a push/reply) stays and is the next thing to read
  (QB-1171, below, takes 20 instructions of it back on every ask).

- **The ask registry's warm path resolves the owner's FIFO in one inline step: on Apple clang 21 / arm64
  the split shape of the entry above cost +12-14 % per ask on the Savina bank-transaction cell at one
  core, and this shape reads level with the released 3.3.0 (Huly QB-1154).** The first cut resolved the
  FIFO in two steps -- a lookup returning null when the core, the directory or the page was not the
  current one, then an out-of-line `admit` -- and on the M4 Pro that cost 40-75 cycles per transfer with
  an identical instruction count (1 345-1 358 per transfer on both), the PMU samples landing on the asking
  coroutine's return site after `ask_awaiter::await_suspend`, in code that had not changed; neither
  64-byte function alignment nor two code paddings nor the TLS initialisation shape moved it, and
  `deadline_arm` was byte-identical. `owner_queue` now resolves the FIFO in one inline function (the
  core selected, the directory grown and the page created on `[[unlikely]]` branches that call out of
  line, each once), `take` pops from it and `release` pushes to it after the other-core test, exactly the
  control shape of the 3.3.0 registry over the constant-initialised table and raw directories of
  QB-1114 (QB-1171, below, then took the release off this resolution: a bound entry is pushed into the FIFO
  its slot recorded at the take). Measured by `qb-vs-others` on the M4 Pro (Apple clang 21, unpinned, three physical copies a
  side in one seeded order, 12 launches of 3 + 1 per configuration, bootstrap 95 % of the ratio of
  medians, `results/macbook-m4pro-macos-clang21/qb-branch-develop/bisect-1c-variants/final-census/`):
  `savina/bank-transaction` per transfer against released 3.3.0, the split shape -> this commit:
  1c-spin +12.1 % -> -0.7 %, 1c-park +13.2 % -> -0.4 % (both overlapping the release), 2c-spin +2.9 % ->
  +1.4 %, 2c-park +2.7 % -> +1.2 % (overlapping); bitonicsort (541 869 pushes a repetition, no ask) +1.6 /
  +1.4 % -> -0.2 / -0.1 %; a-star and fib level on both. The MSVC listing of the entry above is to be
  re-read on this shape by its author: the one inline function is what that listing asked for, and
  `QB_MSVC_FORCEINLINE` stays on it.

- **An ask's release pushes its entry into the FIFO its slot recorded at the take instead of resolving the owner's
  directory again: 26 fewer instructions on the path every ask ends on, on Apple clang / arm64 (Huly QB-1171).**
  `ask_table::release` re-did, on every ask, the walk `take` had just done -- the current-core compare, the
  directory, the band test, the page, the FIFO. `take` now records the FIFO it resolved in the ask's slot
  (`qb::detail::ask_slot::queue`, an opaque `void *`: the registry's types are private to `Actor.cpp`), and the
  release of a bound entry pushes straight into it, read beside `slot->owner`; FIFO pages never move once created,
  so the address stays valid for the thread whichever core it serves when the ask ends. An unbound entry (no slot:
  only the codec tests take one) walks the thread's core directories. The registry entry stays 16 bytes (a
  `static_assert`); `ask_slot` grows from 32 to 40 bytes in every asking coroutine frame. Nothing of the contract
  moves: forged ids, double releases, exhausted generations, owners and late replies behave as before. Counted on
  the probe binaries: the bound release in `ask_unregister` 87 -> 61 instructions on Apple clang 21 / arm64 (two
  saved registers fewer), `ask_take`'s bound path 28 -> 27 (its bound branch `[[likely]]`: without it the bound
  path ended on a taken jump into the tail the unbound one fell into); -20 Ir a release under g++ 14 (callgrind,
  the x86 count on the ticket). Measured on the M4 Pro (Apple clang 21, unpinned, three physical copies a side,
  8 seeded rounds, each side linked against its own libraries, every cell read across placement families as the
  x86 census was): `qb-vs-others`' `ask-any-scatter` probe over seven families -- no cell robustly slower in any,
  the medians of the family ratios 0.984-1.002 (`same` N = 1, 2, 4, 8; `cross` N = 1, 2, 4); `dev/bench` over
  six families -- `BM_Ask_RoundTrip_SameCore` -3.1 % in every family, `CrossCore` moving with the build both ways
  around parity (median 0.996), the scatters level. On x86 (a census of seven g++ and MSVC families)
  neutral or better in every cell. The ticket's other two trims stay out: `obsolete` inlined on the hot miss gained
  no robust time and leaned slower in two cells on x86; `await_suspend` forced inline was placement there and
  MSVC refuses it (C4714). Proven by five new `qb-core-test-unit-actor-id` cases -- a bound entry released while
  the thread serves another core returns to its owner's FIFO, an unbound one too, a service instance's to its
  tag's FIFO, the recorded FIFO outlives the registry growing under it, and an entry retires at its last
  generation after 2^26 - 1 asks (an optimised build drives it in about a second; a -O0 build says it does not)
  -- all green on the previous registry too (they pin what the change relies on), and by eleven mutants of the
  release and its tests, all caught.

- **The engine start reads the calling thread's affinity mask once, and asks a host that pins nothing for
  nothing (Huly QB-1111).** `Main::start()` reads `qb::detail::inherited_cpus()` once for every core and hands
  it to each core's thread through `CoreSpawnerParameter::inherited_cpus` (a span over a local that outlives the
  start barrier); every core used to read the mask itself -- on Linux a `sched_getaffinity` and a walk of the
  whole 1 024-bit `cpu_set_t`, per core, per start, for one answer -- and the start warning of QB-1082 read it
  a second time (`qb::detail::usable_cpus(std::span<unsigned const>)` is the overload it uses now; the
  no-argument form reads the mask and calls it). The three Linux walks of a `cpu_set_t` (the inherited mask,
  the caller's capture and its restoration) end at the mask's last CPU (`CPU_COUNT`, `bitset::count()`).
  On a host whose kernel implements no affinity policy -- Apple Silicon, where `CPU::ThreadPinningSupported()`
  probed `KERN_NOT_SUPPORTED` once -- `qb::detail::pin_current_thread()` and `current_thread_affinity()`
  return without a call: every core of every engine paid a `thread_policy_set` Mach trap answered that way,
  and `start(false)` a `thread_policy_get` as well, for the same answer. The contract of QB-1081 / QB-1083
  is unchanged (a default core takes the CPU of the mask at its position, an explicit CPU outside the mask
  is refused and named, the calling thread of `start(false)` gets its affinity back); `core-affinity` passes
  as before. Measured on the macOS M4 Pro, on the engine-start benches of `dev/bench` with the preset's binaries before the edit and the same preset rebuilt over it, three physical copies a side, 8 rounds in a seeded order, the host quiet measured: the per-engine cost -- the intercept of the N-slope of `BM_Coroutine_SpawnThroughput` (N = 100 / 1000 / 5000, one engine an iteration) -- 7.53 -> 5.54 us with the per-coroutine slope unchanged (39.3 -> 39.7 ns), the N = 100 cell 10.66 -> 9.07 us (-14.9 %, CI [-15.5 .. -14.4]), N = 1000 -4.3 %, N = 5000 level; `BM_Engine_Lifecycle` (a start and a join of ~280 us, 1 and 2 cores) level within its 4-6 % spread. Linux and MSVC are to be re-read by the
  x86 session (the instruction count per engine start, `callgrind` / the N-slope of
  `qb-core-bench-coroutine-spawn-latency`).

- **The character pipe formats integers in place and writes a char, a string or a view inline: on MSVC
  an HTTP/1 response serialises 13-15 % faster, a Redis argument list 7 %, a `put_in_pipe` 16 %; on g++ 14
  a publish-style put is 26-66 % faster, and no measured cell is slower (Huly QB-1151).** `pipe<char>::put(const U &)` formatted every integral value through `std::to_string`
  -- a temporary `std::string` built, formatted, copied and destroyed for each length, count and status
  written -- and `put<char>`, `put<std::string>` and `put<std::string_view>` were explicit
  specialisations defined out of line, one call per byte or per string from every serializer. The
  generic `put` now formats an integral value with `std::to_chars` into a stack buffer (`bool` and
  floating-point values keep `std::to_string`), the three specialisations are replaced by inline
  non-template overloads (a template-id call such as `put<std::string>(s)` still compiles through the
  generic `put`, which forwards a char and anything convertible to a view to them), and
  `put<unsigned char>`, `put<const char *>` and `put<pipe<char>>` stay as they were. `allocate_back` is
  untouched: the variant that moved its slow path out of line gained more on the serializers (RESP
  -23 to -33 %) but cost 13-22 % to a bare `allocate_back` + `memcpy` loop over a local pipe, because a
  slow path taking `this` keeps the pipe out of registers; that trade was refused. Measured against the
  released 3.3.0 on an i9-12900K, 3 physical copies a side, seeded order, 4 rounds, bootstrap 95 %:
  MSVC 19.51 `Http1Serialize_FixedLengthResponse` -13 to -15 %, `HeaderBlock` -12 to -15 %,
  `ReplySerialize_PutInPipe` -16 %, `MultiBulk` -6 to -7 %, `JsonInteger` -5 to -9 %, `Pipe_PublishStylePut`
  -8 to -17 %, every other cell level (0 slower of 27); g++ 14 (WSL2, both sides built with
  `-falign-functions/-loops/-jumps=64`) `PublishStylePut` -26 to -66 %, `Http1Serialize` -3 to -9 %,
  `JsonInteger` -3 to -8 %, `MultiBulk` and `PutInPipe` level, the bare pipe and framing loops level with
  identical code. Instructions per 201-argument multi-bulk (callgrind): 57,710 -> 47,054.
- **A core parked on its mailbox, and `qb::test::TestKit`'s watchdog, time their wait without reading the time of day on
  Apple (Huly QB-1227).** A core with a latency and no io watcher parks on its mailbox's `std::condition_variable`, the
  wait capped by the latency and by its earliest request deadline. libc++ on Apple has no `pthread_cond_clockwait`: its
  `wait_for` -- and its `wait_until` of a `steady_clock` instant alike -- turns the wait into an absolute deadline of
  `system_clock::now()`, which libpthread turns back into a relative wait with its own reading of the time of day. The
  wait moved by whatever separated the two readings: a step of the time of day landing between them (well under a
  microsecond), or a process whose `system_clock::now()` is interposed by a time mock -- with it 5 s ahead, as
  `qb-core-test-system-delay-clock` injects, a 300 ms `ask` on a core with a 1 ms latency timed out 5.3 s in and a 300
  ms TestKit watchdog fired 5 s late. A real step during a park does not move it: libpthread waits the relative time on
  the kernel's clock. Both waits now go through `qb::detail::wait_for_monotonic` (`<qb/core/detail/monotonic_wait.h>`):
  on Apple `pthread_cond_timedwait_relative_np`, re-armed from `qb::mono_now()` after every wake -- two monotonic reads
  and one call per wake, where libc++ made six `steady_clock` reads, a `system_clock` read and libpthread a time-of-day
  read; elsewhere the standard library's `wait_until` of an end at most a day after a fresh reading, re-armed the same
  way (timed on `CLOCK_MONOTONIC` by libstdc++ on glibc 2.30 or newer) -- `wait_for` read the clock again, and where
  libstdc++ has no `pthread_cond_clockwait` (musl, glibc before 2.30) it moves a `steady_clock` end to `system_clock`,
  whose headroom is smaller: a timeout of some 236 years or more overflowed there all the same. A timeout of zero or
  less returns `pred()` at once, as `wait_for` does. A timeout past the clock's range no longer overflows `now +
  timeout` on any platform: TestKit's watchdog then waits without end, and a core's park never asks for one: it lasts a
  second at most (both under Fixed). Proven by `DelayClock.ACoreParkedOnItsMailboxWaitsOnTheMonotonicClock` and
  `DelayClock.ATestKitWatchdogWaitsOnTheMonotonicClock`, red on the base on macOS, with
  `DelayClock.ACoreParkedOnItsMailboxWaitsItsDeadlineWithoutAStep` as the positive control and the CPU the process burns
  as proof the core parked rather than spun; by `DelayClock.ACoreWithTheLongestLatencyStillSeesAStop`; by
  `qb-core-test-unit-monotonic-wait`, the helper held to `wait_for`'s contract and to both past-range answers; and by
  mutants: the park and the watchdog back on `wait_for`, the helper's Apple branch off, a timeout reported as the
  predicate satisfied, a relative wait a thousand times too short (a spinning park), the saturation removed, and the
  past-range answer ignored are caught; an ignored error of the relative wait cannot be provoked with a valid condition
  variable and mutex. The park's cost is level -- qb-vs-others' `parked-cadence` probe (a `cv` park on every pass), 8+8
  interleaved runs per latency on the M4: a mean park of 128.9 against 128.9 us at 100 us, 1186.2 against 1187.2 us at 1
  ms.

- **qb refuses at configure an OpenSSL older than 3.0, its real minimum, instead of failing at its compile (Huly
  QB-1213).** qb calls OpenSSL 3.0's EVP_MAC API (`crypto.h` declares deleters for `EVP_MAC`, `crypto.cpp` calls
  `EVP_MAC_fetch()`), and `find_package(OpenSSL)` asks no version -- asked one, a 1.1 would be "OpenSSL not found",
  naming no minimum. An OpenSSL 1.1 or 1.0.2 whose headers, libssl and libcrypto agreed therefore configured and failed
  at the compile, far from its cause and with no remedy: measured on a fake 1.1.1w prefix (stub headers,
  `libssl.1.1.dylib` and `libcrypto.1.1.dylib`), the base configured it with SSL on. `_qb_check_openssl()`
  (`cmake/qbOpenSSL.cmake`) now stops the configure on every platform when either of two readings is below 3.0 -- the
  version FindOpenSSL reports, or the one the header itself says (`OPENSSL_VERSION_NUMBER`'s `0xMNN...`, a literal
  before 3.0), which answers where FindOpenSSL reports none or a newer one -- and on LibreSSL's marker, its API being
  OpenSSL 1.1's whatever its numbers say, naming each reading (LibreSSL's own version too), the three entries and the
  remedy: another OpenSSL through `OPENSSL_ROOT_DIR` with the three entries removed -- on Windows `-U "LIB_EAY*" -U
  "SSL_EAY*"` for the two libraries, FindOpenSSL caching them there under those names -- in the same build directory,
  the command on a line of its own that CMake prints unwrapped, or `-DQB_WITH_SSL=OFF`. An error, not a build without
  TLS that nobody asked for, as for QB-1190's split cache; headers that old whose majors disagree keep their own
  message, now naming the reading that was old. An OpenSSL so refused leaves what the build directory had as it was, and
  so does the zlib its search found for a static one: one that never had an OpenSSL, the refused one removed afterwards,
  goes on without TLS as if none was ever found; one that had an OpenSSL 3, which an update replaced by the refused one,
  still stops on its loss. BoringSSL, whose version is in `base.h`, not in the `opensslv.h` read, passed: QB-1262
  refuses it (below); AWS-LC's `opensslv.h` keeps a 1.1 version under `#if 0`, which both readings take: refused for its
  age. `qb-io-test-unit-quic-openssl-verdict`: `openssl-1.1` and `libressl` now fail the configure; new cases refuse a
  1.1 or a 1.0.2 read by the header alone or by FindOpenSSL alone, LibreSSL by its marker alone, an old split read by
  the header alone, an old OpenSSL where majors are not compared (FreeBSD) and on Windows, and an OpenSSL refused then
  removed: one major or split in a build directory that had none, one major in one that had an OpenSSL 3 and in one
  QB-1185's code configured; they pass 3.0 read either way and OpenSSL 3's own header, whose `OPENSSL_VERSION_NUMBER` is
  an expression. The command a refusal prints is taken from its output and run as printed, with nothing else, on the
  refused build directory -- off Windows to an OpenSSL 3 found and read again there, on Windows too, MSVC's debug and
  release libraries included. `qb-io-test-unit-found-libraries`: a static OpenSSL 1.1 refused leaves its zlib had or not
  as it was. INSTALL.md, `building.md`'s platform notes, README.md's options table, `ssl_transport.md`,
  `cmake_dependencies.md` and `qb.llm.md` say the minimum.
- **qb refuses at configure an OpenSSL whose `opensslv.h` carries no version, BoringSSL's, instead of failing at its
  compile (Huly QB-1262).** BoringSSL keeps its version in `base.h`; its `opensslv.h` only includes `crypto.h`, so
  FindOpenSSL reports no version and the header says none: QB-1213's two readings were empty, nothing was refused --
  never a guess -- and the configure passed with SSL on, to fail at the compile on `EVP_MAC_fetch()`, which BoringSSL's
  `evp.h` does not declare (measured on the train-5 reviewer's BoringSSL-shaped prefix: configure rc 0, `Found OpenSSL:
  ` with no version). `_qb_check_openssl()` now also reads `OPENSSL_VERSION_NUMBER`, `OPENSSL_VERSION_STR` and
  `OPENSSL_VERSION_MAJOR` in `opensslv.h` and in the files it includes with a relative quoted `#include`, two levels
  deep, comments removed first -- Node's installed `opensslv.h` is two levels from the one that carries its version --
  and, FindOpenSSL reporting none, refuses one in which none is found, naming the files read and the angle includes not
  followed (BoringSSL's `<openssl/base.h>`, or a wrapper's `<openssl/opensslv-x86_64.h>`: the compiler's to find) and
  printing QB-1213's remedy, the command on a line of its own; refused, what the build directory had is left as it was.
  A version found in an included file is held to 3.0 as `opensslv.h`'s own is, and BoringSSL's or AWS-LC's marker
  (`OPENSSL_IS_BORINGSSL`, `OPENSSL_IS_AWSLC`) in a file read refuses whatever version it says. `opensslv.h` is found by
  `if(EXISTS)` or by a glob: the first is false for a file that cannot be read, the second lists none under a directory
  whose name holds brackets. A file of that chain that cannot be read, an include not there, an absolute one or one
  deeper than two levels decides nothing: the configure goes on, as before, and a warning names it. AWS-LC's
  `opensslv.h` keeps `OPENSSL_VERSION_NUMBER 0x1010107f` under `#if 0`, which FindOpenSSL reports as 1.1.1g (measured,
  CMake 4.4.5) and QB-1213's reading takes as 1.1: refused for its age. Witnessed in
  `qb-io-test-unit-quic-openssl-verdict`: a BoringSSL-shaped header and an empty one refused with the remedy, the
  printed command run as printed finding an OpenSSL 3, the refused one removed leaving a build directory that never had
  one; refused too, an include and a define commented out, a 1.1 version and BoringSSL's marker found in an included
  file, an angle wrapper (named), a BoringSSL header under a directory named with brackets, one on Windows (with its
  remedy) and one over a cache split across majors (for its version, not as split); Node's two-level wrapper, a
  one-level one, a version FindOpenSSL reports, `OPENSSL_VERSION_STR` alone and a real OpenSSL 3 header passing; an
  include not there, too deep, absolute or unreadable, and an unreadable `opensslv.h`, passing with a warning that names
  the file.
- **An installed qb whose consumer finds OpenSSL, or a libngtcp2, on another major than qb's reports qb not found, with
  the remedy (Huly QB-1256).** The generated `qbConfig.cmake` warned on both, and went on: a qb built against OpenSSL 3
  then linked a libssl 4, across OpenSSL types in qb's public API (`SSL_CTX*` is in the signature set), and failed at
  link or at load, its cause scrolled away; libngtcp2 on another OpenSSL major than this project's crashes at the
  first QUIC handshake (QB-1183). Both now set `qb_FOUND` false (under the name the consumer asked for) with the
  reason: the OpenSSL versions and paths, or both majors with each library, and a remedy on a line of its own, which
  CMake prints unwrapped -- this project's OpenSSL entries removed with `OPENSSL_ROOT_DIR` at an OpenSSL of qb's major
  (`LIB_EAY*` and `SSL_EAY*` on Windows), or, where libngtcp2 is the side off qb's major, its five entries removed with
  `Ngtcp2_ROOT` at one built against it; or a rebuild. Only the major is compared, as before: a newer minor of qb's
  passes in silence. This project's OpenSSL libraries read off qb's major where its headers are on it (the QUIC
  verdict reads the libraries) are the same boundary and report qb not found too, libngtcp2 agreeing with them or not
  -- on Darwin and Linux, where a library's file name carries its release's major, as qb's configure compares, and on
  Windows, where OpenSSL names its DLLs by it (QB-1184, under Fixed); on another system the readings are compared with
  each other alone, and a conflict prints both sides' remedies.
  `Ngtcp2_ROOT` reaches the search whatever the consumer's minimum: `qbConfig.cmake` sets CMP0074 in its own policy
  scope, before `find_dependency()` is defined. The consumer's module path is restored and `qbConfig.cmake`'s own
  variables unset (the component loader's were left before); the records of its searches stay in the cache.
  `qb-io-test-unit-installed-quic-openssl` expects the reports (and a found qb where nothing differs, a newer minor
  included), and a consumer project, by the real searches on planted libraries, takes each printed command from the
  output and runs it as printed, on the build directory the report stopped: it finds what it names, and qb -- from a
  project whose policies predate CMP0074 too, and with MSVC's names on an emulated Windows.
  `scripts/check-installed-quic-openssl.sh` (QB-1219's `installed-quic-consumer` lane) expects, for each library on
  the next major, the configure stopped on that report -- its only error, naming each major and libngtcp2 by the path
  found, with the side's remedy printed on its own line and not the other side's -- where it expected the warning.
  INSTALL.md, `quic_transport.md`, `qb.llm.md` and QB-1201's notes say so.
- **qb's `sanitize` lane runs LeakSanitizer (Huly QB-1246).** Its `ASAN_OPTIONS` set `detect_leaks=1`, Linux's own
  default: it had been 0 since 2026-06-17, with no reason recorded, and the reasons test headers gave later -- a
  coroutine frame pool not drained at thread exit (it is since 2026-06-26), cross-core asks leaving a fixed teardown
  residual -- are not what the suite shows. Under the lane's preset (`sanitize`: Debug, ASan + UBSan) with clang 19
  and g++ 14, LeakSanitizer's only report in the whole standalone suite was the forked child's of
  `qb-io-test-system-logger-fork-exit`, fixed under Fixed. With it off, the lane could not fail a test whose witness
  is a leak report, such as QB-324's address list, QB-354's zlib state or `ssl-context-value`'s contexts. The
  thirty-one test files whose comments said their suite runs with leak detection off now say what holds, line for
  line, and so do the patterns library page and the testing reference.

- **A `CoroutineScheduler` destroys the coroutines it owns when it is destroyed, and abandons them only in the
  orders where it cannot (Huly QB-1246).** Each spawned root goes with its chain down to the awaiter parked on a
  watcher, whose destructor stops it, then the frames queued and the frames completed, sixteen passes at most. It is
  what `~listener`, `reset_coro_scheduler()`, `recycle()` and a `VirtualCore`'s teardown always did. A scheduler
  owned directly abandoned its parked coroutines instead (Finding 2.B.8): 20 of 21 awaiter families leaked, the 21st
  (a root parked on a mutex) ran on after its owner, and the tally counted frames the scheduler did not own while it
  missed every root parked on an awaiter that registers nothing. It now abandons -- destroying nothing, parked,
  queued and completed frames alike -- when it is destroyed after its thread's `listener::current` (static storage,
  a thread_local built before the listener), on another thread than the one that built it, from inside one of its
  own coroutines, or still owns coroutines after the sixteenth pass (those only). The WARNING line on stderr names the
  order, and `abandoned_coroutine_frames_total()` -- the name is kept -- counts the coroutines the scheduler owned
  and could not destroy, a root once whatever it awaits. `report_abandoned_coroutine_frames()` takes the order as a
  third argument (`coroutine_abandon_reason`). `recycle()` and `destroy_all_suspended()` do nothing in those
  orders. Two cases of `qb-io-test-unit-scheduler-abandoned-frames` pinned the old tally and are rewritten; the
  refused orders are pinned by `qb-io-test-unit-scheduler-teardown-orders`, each in a child process.
- **`std::exit()` from inside a coroutine destroys no coroutine (Huly QB-1246).** `exit()` in a coroutine body ends
  the thread's listener from inside one of its scheduler's coroutines. The teardown destroyed every coroutine the
  scheduler owned, the one that was executing included: a heap-use-after-free in `~channel`, or the executing
  frame's locals destroyed under it. The scheduler now abandons them all and says `FROM INSIDE one of its own
  coroutines`: no coroutine local is destroyed, the exiting coroutine's or another's, as for `exit()` in a nested
  call. It holds under a `run_ready()` drain and where qb-core resumes a coroutine inline -- an `ask` reply and an
  actor's `onInit()`, both marked for the time of the resume (+9 instructions per `ask` reply, callgrind, g++ 14 at
  -O3: +0.5 % to +0.7 % of a same-core round trip). No coroutine is RESUMED either: the passes the listener's
  teardown runs to let its watchers go pump the loop alone while that mark is set -- a whole pass resumed the
  coroutines queued behind the exiting one, and each that finished destroyed its locals in the middle of the exit.
  A coroutine resumed by hand from user code is not seen.
- **After a thread's `listener::current` is destroyed, what reaches it is dropped, answered "nothing" or stopped on
  one named line (Huly QB-1246).** The destructors of objects with static storage, and of thread_locals built before
  the listener, run after it. A per-thread record that outlives the listener now decides, for every member. A
  hand-over is dropped: a wake, a module's completion, a completed frame, a cleanup, `defer()`, the registration an
  io object releases. A query answers "nothing". A request that needs the loop or the scheduler -- a coroutine
  resumed there that suspends, yields or spawns, `coro_scheduler()`, `listener::current.loop()`, `registerEvent()`
  (a new io object, an `async::callback`), `arm_wake()`, `run_once_for()`, the free `async::run()` family -- stops
  the process on `qb: <request> was requested after that thread's event loop (listener::current) was destroyed --
  nothing can run on that thread any more`. Until now these read the destroyed listener and its freed loop: SIGSEGV
  in `ev_now_update`, `0xC0000005` on Windows, or a scheduler rebuilt inside the destroyed object. `run()`,
  `has_work()` and `nb_invoked_event()` carry no test, since a core calls them on every pass; in an AddressSanitizer
  build the thread's listener is poisoned once its destructor has completed, so the sanitize lane reports a late
  touch of them (`qb-io-test-unit-listener-after-loop` holds the control, on clang, MSVC and g++ at -O0).
- **`listener::current` builds its event loop on the first use that needs one (Huly QB-1246).** MSVC constructs
  every thread_local of a module at each thread's start: every thread of a Windows process built a
  `listener::current` -- an event loop, its wepoll port, a 200 µs calibration of the CPU counter -- whether it used
  qb or not. The thread's listener is now constructed without its loop, and builds it when an event is registered,
  a coroutine sleeps or waits on a socket, or `loop()`, `arm_wake()`, `run_once_for()`, `backend()`,
  `set_io_poll_interval()` or `set_dispatch_timing()` is called. A thread that uses nothing of qb builds no loop, on
  any platform. `has_work()`, `run()`, `defer()` and `clear()` need none, and ask nothing about the loop's
  existence: the counters they read answer zero until it exists. `listener::current` is still a static data member, and a `listener` built
  by hand still builds its loop in its constructor. Callgrind, g++ 14 at -O3, the calibration's spin left out: a
  thread that only asks its listener whether it has work costs 17 820 instructions less (the loop it no longer
  builds), a thread that uses nothing of qb costs what it did, and the first use that needs the loop costs about
  800 more than it did -- the loop built by a call instead of the initialiser, +0.4 % of that thread's life, where
  the cell reads 260 against itself. A loop that cannot be created still throws `ev::bad_loop`, from the member that needed it; from a
  `noexcept` one -- `backend()`, `set_io_poll_interval()`, `set_dispatch_timing()`, qb-core's `ask` -- that is
  `std::terminate()`.
- **The thread's record is the fast path to its scheduler and its loop (Huly QB-1246).** `coro_scheduler()`,
  `sleep()`, the `wait_*()` family, the timed channel operations, the timeouts and `ask` read them on that record
  instead of going through the thread_local listener and its initialisation guard. Callgrind, g++ 14 at -O3, against
  the base: `coro_scheduler()` 40 -> 20 instructions, a `sleep()` awaiter built 76 -> 63, a yield 282 -> 234,
  `SpawnImmediate/1000` -12.6 %, `SendForAfterRecvForHistory/1024` -7.6 %, `TimedOpsWonEarly/512` -5.0 %,
  `SpawnThroughput/1000` -2.3 %, `SelectFanIn/256` -1.6 %; a core's pass is unchanged (`run()` 56 -> 56,
  `has_work()` 49 -> 49). `flat_ptr_set::insert()` and `erase()` are forced inline on GCC and Clang for it: the
  teardown's new callers had taken them out of line on the resume path. What costs more: a scheduler's own life +36
  instructions (+57 with a spawn), a loop destroyed +493 and 31 per watcher still on it (teardown only),
  `registerEvent()` + `unregisterEvent()` +12 for the pair (the door, the loop's test, the wrapper's flag read
  first), `ChildTokenChurn/1024` +0.35 % (two instructions per child, in the benchmark's own coroutine).
- **`listener::release()` is how an io object gives its registration back (Huly QB-1246).** `io::async::base`, the
  QUIC endpoint and the tcp connector called `listener::current.unregisterEvent()`, which read the listener before
  it looked at the wrapper. `release()`, static, frees a wrapper `clear()` detached without reaching a listener --
  its owner may be destroyed after the listener that held it -- and unregisters any other from the thread's
  listener. `unregisterEvent()` reads the wrapper's flag first too.
- **`~listener` ends with nothing registered and no scheduler (Huly QB-1246).** It ran `clear()`, then destroyed the
  scheduler's coroutines, once: what those destructions registered -- an `async::callback` posted by a coroutine
  local's destructor -- stayed on a loop about to be destroyed, never destroyed, its descriptor held until the
  process ended. It now repeats both, sixteen passes at most, and the scheduler is destroyed
  while it is still the listener's, so what its coroutines' destructors spawn or wake is destroyed with it.
- **qev: `ev_loop_destroy` detaches every watcher still started on the loop (Huly QB-1246).** qb's copy of the loop
  and qev change together (22 files byte-identical). A watcher left on a destroyed loop reads inactive and not
  pending, a late stop returns at once, and a signal the loop watched is back to its default action. The loop now
  writes to those watchers, so a raw watcher that is started when its loop is destroyed must still be allocated then:
  free it after the loop, or stop it first. Nothing in qb, the modules or the examples frees one started (audited).

### Fixed

- **A translation unit that defines `DEBUG` compiles qb's headers, and qb builds where `DEBUG` is defined (Huly
  QB-1284).** A Debug build often defines `DEBUG` -- Xcode's Debug configuration defines `DEBUG=1` --, and the macro
  rewrote nanolog's `LogLevel::DEBUG` and every `QB_LOG_DEBUG` that named it, as in 3.3.0: `#define DEBUG 1` then
  `#include <qb/io.h>` did not compile (`expected identifier` at the enumeration, measured with AppleClang 21, clang
  22 and GCC 16), nor did a header that expands `QB_LOG_DEBUG` (`qb/io/async/tcp/connector.h`), nor qb-io's own unit
  `io.cpp` for a parent that embeds qb with `DEBUG` defined at directory scope (`nanolog.cpp`'s `to_string` and
  `logger.cpp`'s load-time level). nanolog.h declares its levels between `#pragma push_macro("DEBUG")` and `#undef
  DEBUG`, and `#pragma pop_macro("DEBUG")`, so the consumer's macro is its own again past the header, and
  `QB_LOG_DEBUG`, `nanolog.cpp` and `logger.cpp` name the level through `nanolog::log_level_debug`, a constant no
  macro spells -- the spelling for a translation unit that defines `DEBUG`
  (`readme/6_guides/production_checklist.md`), a `qb::io::log::Level`. The layout oracle compares that mode now (none
  differs); `qb-io-test-unit-debug-macro-consumer` defines `DEBUG` before `<qb/io.h>`, expands `QB_LOG_DEBUG` and
  asserts that the macro is still `1` past qb's headers, under every compiler; `qb-core-test-unit-debug-macro-sources`
  checks every unit of every library target the build defines under `src/qb`, found at the end of the configure and
  never listed by hand -- today the loop's `ev.c`, qb-io's `cpu.cpp`, `slab.cpp`, `io.cpp` and `quic.cpp`, qb-core's
  `core.cpp`; a library added there is checked too -- for syntax (`-fsyntax-only`, `-Zs` for MSVC) with its own
  target's flags of the configuration, every `-DNDEBUG` of them taken off rather than relying on a compiler's order of
  `-D` and `-U`, then `-UNDEBUG -DDEBUG=1`, after a control that the macro reaches the unit and that a unit refusing
  `DEBUG` is refused (`qb_add_debug_macro_build_test()`, `cmake/qbAbiLayout.cmake`; 6 units in 4.4 s, no code
  generated). A unit's compiler, its kind and the variables its flags are written from are read where its language is
  enabled -- C in `src/qb/ev` alone when qb is configured on its own, where `cl` would otherwise have been handed
  `-fsyntax-only` and compiled and linked --, a compiler that says it ignored an option fails the unit, and
  `qb-core-test-unit-debug-macro-scope` holds the scoping on a fixture whose C is enabled in a subdirectory: each
  unit's option is the one its own language's kind takes, as that directory has it (`-Zs` for both under `cl` and
  clang-cl), and a C compiler planted of the other kind than the C++ one is followed; and a unit and an include
  directory under a path beyond ASCII. The units and flags are read as UTF-8; a library of `$<TARGET_OBJECTS:...>`
  takes its units from that library, a unit the build generates is read where CMake writes it, a shared library's unit
  gets its export symbol (`DEFINE_SYMBOL`), and a compiler given with an argument (`CXX="ccache clang++"`) is run with
  it right after the compiler; the objects of a library named through its ALIAS are that library's, a source listed
  through `$<BUILD_INTERFACE:..>` is the one it names and one through `$<INSTALL_INTERFACE:..>` none, an IMPORTED
  library's objects stop the configure saying prebuilt objects cannot be checked, a unit is compiled in its language
  as the build gives it (`-TP` for every C++ unit under `cl` and clang-cl, the explicit option for a source given
  another LANGUAGE than its extension's: under `cl` a `.c` given LANGUAGE CXX had been checked as C), and clang-cl is
  given its source after `--` (a path beginning `/U...` is no `/U` option). The scope test's fixture holds those
  shapes and the check passes on its units, a compiler behind a launcher (`cmake -E env`; not under the Microsoft
  kind, which CMake reads from the driver's name), and two stand-ins run by `cmake -P`, on every host, Windows
  included: a compiler that says it ignored an option is refused, in each of the four wordings the check reads (a
  localized `cl`'s D9002, "ignoring unknown option", clang's "unknown argument", GCC's "unrecognized command-line
  option"), the refusal asserted for that reason, one that accepts every unit fails the check (the unit planted to
  refuse `DEBUG` compiled), and one that refuses any definition of `NDEBUG` holds that the definitions are taken off;
  the fixture holds a MODULE library's export symbol, a target's own `DEFINE_SYMBOL` and a target name that is no C
  identifier, a library under the root given the objects of one outside it (the configure stops), and the oracle's
  registration given `BODY_FLOOR` without `INCLUDE_ROOT` (the configure refuses it wherever the oracle would run) --
  review A4-F DETAIL 8, the five mutants of the check that passed it; each of its configures gets what the build has,
  the compilers' argument, the toolchain file, the sysroot, the generator's platform and toolset. Neither compiled
  before the fix. On a compiler of the Microsoft kind (`cl`, clang-cl) the check's command carries no
  debug-information option -- `/Zi`, `/ZI`, `/Z7`, `/FS` and every `/Fd...`, in either spelling, exact tokens: `/Zs`,
  `/Zc:...`, `/Zp<n>`, `/Zl`, `/Zo`, `/Fo`, `/FI`, `/FA` are kept --, and every compile of the check runs in a working
  directory of its own, removed after: under the Debug presets' `/Zi`, the two DEBUG entries that ctest starts
  together opened one `vc140.pdb` in the entries' directory (`C1041`, the Windows gate's four presets with debug
  information), and the check called it the macros' failure. A control that fails for another reason than its own
  `#error`, and a unit planted to refuse `DEBUG` that does, are said as the compiler's failure, with its output. The
  scope test holds the command built for that kind from a flag list with every such token and its neighbours, two
  checks at once from one working directory with `/Zi` in their flags (a `cmake -P` stand-in that opens `vc140.pdb`
  there as `cl` does and writes a listing beside it: both pass, nothing is left), and the two failures told apart, on
  every host. CMake 3.25's `CMAKE_MSVC_DEBUG_INFORMATION_FORMAT` (CMP0141, NEW from a 3.25 floor) gives the format
  outside the flags variables the check reads; under qb's 3.24 floor `/Zi` comes in `CMAKE_<LANG>_FLAGS_DEBUG`, which
  the check now drops.

- **`tls_server_end_point()` hashes an RSA-PSS certificate with the digest of its signature, and gives no hash for a
  signature that has no digest (Huly QB-1283).** `qb::io::tcp::ssl::socket::tls_server_end_point()` -- the RFC 5929
  channel-binding value a SCRAM-SHA-256-PLUS client mixes into its proof -- read the hash function in the certificate's
  signature OID (`OBJ_find_sigid_algs`) and took SHA-256 where the OID names none. An RSA-PSS signature names its digest
  in its parameters, not in its OID: a certificate signed RSA-PSS with SHA-384 was hashed with SHA-256, 32 octets, where
  the digest of its signature is SHA-384 -- what RFC 5929 section 4.1 names and what `X509_get_signature_info` gives
  (measured on OpenSSL 4.1.0: `sig=RSASSA-PSS`, `digest=SHA384`), what libpq sends for the same certificate (48 octets
  of hash in its channel-binding data, measured with libpq 18.7 and 14.25), and what a PostgreSQL server computes: 18.7,
  presenting such a certificate, accepts the binding of a client that hashes so (run with qbm-pgsql). The two sides of a
  binding disagreed -- a server that hashes with the signature's digest refuses the client's proof --, and qbm-pgsql has
  no way to turn binding off. The digest is now read with `X509_get_signature_info`. A signature that has no digest of
  its own -- Ed25519 is the common case; Ed448, RSA-PSS without parameters and others end the same way -- and an
  algorithm OpenSSL does not know now give NO hash, where both were hashed with SHA-256: RFC 5929 section 4.1 leaves the
  binding undefined there, and PostgreSQL and libpq refuse to compute it ("could not find digest for NID UNDEF": libpq
  18.7 and 14.25 against an Ed25519 certificate, and a PostgreSQL 18.7 server presenting one, run). That SHA-256 was a
  value no peer shares: a `p=` binding sent with it could only end in the server's error. A caller that must bind treats
  an empty value as a refusal (qbm-pgsql does, naming the cause). Unchanged: MD5 and SHA-1 are upgraded to SHA-256, and
  a signature algorithm naming a digest OpenSSL has no method for (md2WithRSAEncryption) gives no hash, with a peer
  certificate present. `qb-io-test-system-ssl-socket-loopback` holds it over TLS loopbacks whose server certificates are
  made in the test: RSA-PSS / SHA-384 (48 octets, the SHA-384 of the DER, where it read 32), Ed25519 and a signature
  algorithm OpenSSL does not know (no hash, a peer certificate present, where each read 32 octets), and, unchanged, RSA
  / SHA-256, ECDSA / SHA-384, a certificate naming MD5 and one naming SHA-1 (SHA-256), a certificate naming a digest
  that cannot be computed and a session with no peer certificate (no hash).

- **What concerns one datagram no longer ends a UDP object, and a datagram is read whole or dropped, never truncated
  (Huly QB-1284).** A UDP object -- `udp::server`, `udp::client`, any component on `transport::udp` -- serves every peer
  through one socket, and several conditions that concern ONE datagram ended it (`event::disconnected`) or handed over a
  datagram that was not whole. A read took 65507 octets, IPv4's largest payload, where an IPv6 datagram carries up to
  65527: one past 65507 was truncated in silence on Linux and macOS, and refused on Windows (`WSAEMSGSIZE`), which ended
  the object -- any IPv6 sender ended a qb UDP server with one datagram. A datagram longer than the room under
  `max_read_buffer_size()` was dropped by the transport, and then the object ended with `buffer_overflow`: the cap set
  to protect it was the way to end it. A send its destination refuses -- unreachable, of another family, an AF_UNIX peer
  gone (`ENOENT`), a firewall's `EPERM` -- ended the object for every other peer. An AF_UNIX peer that stopped reading
  did not end it, and stalled it: the answer its full queue refused -- a would-block on Linux, where the sender stays
  writable, `ENOBUFS` on XNU -- was retried at once, for ever, and every answer queued behind it waited; and on Linux,
  once a quarter of the socket's send buffer was charged to what its peers had not read, its sends still succeeding, the
  socket read unwritable and the answers behind waited for a writability that never came -- with every datagram
  published outside a read, from a timer or an actor's event, which nothing was left to send. On Windows
  `udp::socket::init()` turned off one of the two ICMP reports a UDP socket delivers in place of a datagram
  (`SIO_UDP_CONNRESET`, a port unreachable) but not the other (`SIO_UDP_NETRESET`, a time to live expired, on by
  default), and a `udp::socket` made from an `io::socket` turned off neither: the report of an earlier send ended the
  object. Now a read takes up to `udp::socket::MaxReceivedDatagramSize` (new, 65527, the largest UDP payload) and one
  octet past it, to tell a longer datagram -- an AF_UNIX one, an IPv6 jumbogram -- apart; such a datagram, one longer
  than the room under the cap, and what the system reports of one datagram -- on Windows `WSAEMSGSIZE`, `WSAECONNRESET`,
  `WSAENETRESET`; on POSIX a connected socket's reports of an earlier send, `ECONNREFUSED` and its kin, the other hard
  ICMP reports Linux delivers there among them (`ENOPROTOOPT`, `EPROTO`, `ENONET`, and over IPv6 `EACCES` for a
  destination administratively prohibited) -- are taken off the socket and dropped, the read answering
  `qb::io::ErrDatagramDropped` (new, `-3`); the async components serve that dispatch -- its answers written in the same
  pass -- and read on at the next readiness. `EACCES` is also what a security module answers every read with, which no
  read consumes: one peek that does not wait tells the two apart, and a read refused again is the socket's, which ends
  the object as before. A send the system refuses for its datagram -- its size, its destination (a port 0 on Linux, and
  on macOS from a socket bound to every address, a broadcast the socket may not send, an AF_UNIX peer unnamed or gone
  among them, or one that shut its receiving side -- `EPIPE` on Linux, read, `EINVAL` on macOS, measured --), the
  network, an ICMP report -- retires that datagram, `write()` answering `ErrDatagramDropped`, and the queue goes on; so
  does, on POSIX, a datagram to an AF_UNIX destination whose queue is full, named or the peer a connected socket sends
  to with none (see Changed) -- on Linux the would-block that destination answers told from the
  socket's own buffer full and from the peer it is connected to, both waited for, by the system's answer to one more
  send (what is charged to the socket is read first, `SIOCOUTQ` against `SO_SNDBUF`; the peer is sent to unnamed;
  that send never waits, a blocking socket's send timeout included); `ENOBUFS` on macOS and the BSDs --, and a head
  named to an AF_UNIX destination is written without waiting for a writability (`transport::udp::head_writes_on()`,
  new): on in the same pass, 64 datagrams a pass at most, and a pass asked of the loop at its next iteration for what
  a pass left under that budget and for what `publish()` -- `publish() << x` too --, `ready_to_write()` or `start()`
  find queued outside the dispatch of a message, the end of a retired protocol included. That iteration is one as
  any other: its timers and pending events are served between two passes, and its backend polled when it polls --
  under a core's cadence not every iteration does, and the pass comes all the same, as it ends the wait of a blocking
  turn or of a park. A pass that ends on a datagram KEPT for a would-block -- the socket's own buffer full, the peer
  it is connected to -- asks for none at the next iteration, where it would come back for ever, and for a later try:
  1 ms on, doubled each time that datagram is kept again, 50 ms at most (see Changed). A writability, the object's
  next read or its next publication try it sooner; none of them had to come -- past a quarter of the buffer Linux
  reports no writability and wakes nobody, and with more than a quarter held by a peer that does not read, the peers
  that had filled the rest could read all of it while the kept datagrams waited for ever. Nothing is asked of the
  loop by an object that is not started, and what was asked is dropped when the object stops or ends; a failure of the
  socket itself still ends the object, its shutdown for sending among them -- `EPIPE` (`WSAESHUTDOWN` on Windows, read
  in MSDN, not run), which nothing lifts, connected or not, as in 3.3 -- but on Linux for a datagram NAMED to an AF_UNIX
  destination other than the peer the socket is connected to (or by an unconnected socket): such a destination answers
  `EPIPE` too when it shut its receiving side (measured on Linux 7.0, every row of the CI probe, from a connected socket
  and from an unconnected one), and that datagram is dropped and counted -- so an unconnected AF_UNIX socket the
  application shut for sending drops every datagram it names, for ever, on Linux. On macOS an AF_UNIX peer that shut its
  receiving side answers `EINVAL` to every send that reaches it, and nothing else measured gives a send to the peer
  `EINVAL` there (a size answers `EMSGSIZE`, a full peer `ENOBUFS`, the socket's own shutdown `EPIPE`, a peer gone
  `ECONNRESET` then `EDESTADDRREQ`): the object ends, as Linux's `EPIPE` ends it. macOS also stops reporting such a
  socket writable (measured: poll, select and kqueue), so a datagram with no destination waits, never written, until the
  object's next read writes it (3.3 the same). A connected AF_UNIX datagram object whose peer is gone ends at its next
  send to that peer, named or not; a new socket bound at the path is not the peer. On Linux a socket adopted connected
  to an AF_UNIX peer (`udp::socket(io::socket &&)` and its assignment, `getpeername()` read once there) sends a datagram
  named to that peer UNNAMED, through the association, compared in memory -- no system call more a send; a peer gone
  answers there `ECONNREFUSED`, never a transient report on such a socket, and the object ends at that send, as 3.3.0
  did (measured, Linux 7.0); a socket opened again (`init()`) knows no peer. Sent by name -- a client that read its
  server's answer names it --, each send was dropped for ever (`ECONNREFUSED`, `ENOENT` once the path was unlinked), and
  a server bound at the path again received what the client sent while the kernel refused its answers (`EPERM`, the
  client still connected to the one that exited), the client told nothing -- and a datagram named to a peer that
  restarted, the new socket's queue full, was dropped and the socket sent by name from there; and a server alive whose
  path was unlinked is still reached. That holds for every peer of a connected AF_UNIX socket on Linux, named or not: an
  `ECONNREFUSED` through the association comes from the peer alone, dead (an IP socket's stays one datagram's, an ICMP
  report), so a socket pair's end -- Linux reports the other end with no name --, a peer that took a name after the
  adoption (learned from `getpeername()` by the object's transport, on its thread, before it sends a datagram named to
  an AF_UNIX destination -- `udp::socket::write()`, const, reads the name and writes nothing, so two threads sending
  through one socket are as in 3.3.0 between const calls, review X-SEAMS-H, d3; review X-SEAMS-I, d8 --, and reached
  through the association from there: alive, whatever became of its path; gone, at `ECONNREFUSED`, never a new socket
  that took its name -- review X-SEAMS-G, m2, d6; its price: one `getpeername()` per datagram named to an AF_UNIX
  destination, on a socket adopted connected to an unnamed peer, for as long as that peer has no name, for ever if it
  never takes one) and a socket connected behind the object end at their first send too, where they ended only at the
  `ENOTCONN` of a second, a one-shot sender never told (review X-SEAMS-F, m2). The kernel disconnects the socket at that
  refusal, and every later send through it would answer `ENOTCONN`, one datagram's -- a reply target never set. None is
  made: a socket the system refused for good -- a write or a read that failed for the socket, the loop's kill -- is shut
  down and closed at the object's end, as in 3.3.0, WHOEVER ended the object, and its error is told beside the object's
  own reason. One limit, measured on the three bases (review X-SEAMS-H, d2): a kill pending when the object is told to
  `disconnect()` -- another watcher's handler, earlier in the same pass of the loop, ends the object -- merges into that
  `disconnect()`'s `EV_UNDEF` (libev ORs a feed into what is pending), which is never a kill: the object keeps its
  socket and is told its reason alone; a restart on that socket meets the kill then, with nothing pending. That is the
  one order the limit covers. In the other -- a `disconnect()` pending when the kill comes, which qb's loop does not
  make (`ev_run()` invokes what is pending before it polls, and a kill comes from its reify or its poll: under epoll
  `fd_reify()` kills, after the pending pass and before the poll, review X-SEAMS-J, d2) -- the kill is dispatched alone
  under the reason, and the three bases close the socket and tell the kill's error beside the reason
  (review X-SEAMS-I, d5: `async::output<>` kept it, told the reason alone). It was kept when the object also ended
  itself in that dispatch -- a handler that answered, then called `disconnect()`; a `close_after_deliver()` drain, told
  a clean end with its datagram still queued --, and, started again on it, every send was dropped for ever, never told
  (review X-SEAMS-G, m1: measured; the sixth pass's memory of that refusal, removed as unreachable, was met there). A
  datagram socket is kept only by an object that ended itself on a socket nothing refused. macOS answers `ECONNRESET`
  (measured), which ends it. qb never shuts down a datagram socket it KEEPS -- an object that ended itself keeps its
  socket as it is (the entry on a datagram object that ended itself) --, but closing any socket shuts it down first, as
  in 3.3.0: `qb::io::socket::close()` and its destructor, the transport's `close()`, and `udp::socket::disconnect()`,
  which shuts the socket down both ways and leaves it open, as in 3.3.0 -- whose text said it removed the association
  and closed the socket; it now says what it does. A documented limit, on Linux: the shutdown, taken on any socket -- an
  unconnected datagram socket's too, which answers `ENOTCONN` while taking it --, reaches every holder of a shared
  descriptor (`dup()`, `fork()`, SCM_RIGHTS, a socket-activation manager), whose sends it refuses, and a listener stops
  listening for all of them, the shutdown being what wakes a thread blocked in `accept()` (read; said where
  `tcp::listener` is documented); `close(QB_SD_NONE)` closes without it. macOS and the BSDs take a shutdown of a
  connected socket alone: an unconnected datagram socket's and a listener's are refused (`ENOTCONN`, measured), the
  other holders' sends go on and the listener accepts on (review X-SEAMS-F, d2). And an `async::io<>` object serves a
  writability its event carries when its read would block -- not for a TLS read that must write first, which waits for
  writability to read, nor after a read that fails, which ends the object --: a socket the application shut for
  receiving (Linux, every backend: readable for good, its read answering `EAGAIN`, measured on Linux 7.0) or for sending
  (macOS, poll: `POLLHUP` alone, measured, handed as both) wrote nothing of what was queued, the loop coming back at
  every pass (3.3.0 the same) -- it now writes; a stream object there writes, meets `EPIPE` and ends, where the loop
  came back for ever. On Linux the loop still reports a socket shut for receiving readable at every pass while the
  object reads, its read finding nothing (read, not run: a core spun by the application's own shutdown, as in 3.3.0); on
  macOS such a socket -- connected: macOS takes that shutdown of a connected one alone -- is reported readable at every
  pass too, each read answering 0 (measured), which the object delivers as an empty datagram (read; 3.3 the same). macOS
  answers `POLLHUP` only while writability is asked (measured), so nothing more once the queue is written. An error the
  loop reports for a watcher it stopped (libev's `fd_kill()`: a backend that could not watch the descriptor, or found it
  closed) ends an `async::io<>`, `async::input<>` or `async::output<>` object -- a server's acceptor is an `input<>`:
  its listening socket closes, and the default log line of a server's or an acceptor's end prints the error beside the
  reason, where it read "reason=0" (review X-SEAMS-I, d6) -- on every exit of its dispatch, after its read and, for
  `io<>` and `output<>`, its write: only an `io<>` read that would block ended it, with that read's `EAGAIN`, the
  watcher left stopped on every other exit, the object deaf and never told. The error it ends with is a failed read's or
  write's own, the kill's or not -- `EBADF` for a descriptor closed behind the object; a reset read under the kill is
  `ECONNRESET` (review X-SEAMS-H, m1: `async::io<>` tested the kill first for one pass, and told it `ENOMEM`) --, and an
  end of stream under the kill -- the peer's FIN, a read of 0 -- is the stream's end, told clean, reason 0 and no error,
  as 3.3.0 told it, the socket closed (review X-SEAMS-I, d3) --, and otherwise `ENOMEM` (`WSAENOBUFS` on Windows) for a
  descriptor still valid, which the backend could not watch, or `EBADF` (`WSAENOTSOCK`) when asking the descriptor its
  type says it is gone -- that answer alone, on POSIX: a valid descriptor that is no socket, a pipe under a file
  transport, answers `ENOTSOCK` and ends with `ENOMEM` (review X-SEAMS-F, d1); Winsock answers `WSAENOTSOCK` for every
  handle that is no socket, closed or not, which ends with it (read, not run; review X-SEAMS-G, d5). A dispatch the loop
  killed tells no `event::eos` for a queue that held nothing -- an idle object, a read that delivered a message its
  handler answered with nothing, a lingering session (a second `eos`, 466d3d55's too, the session then never released),
  a write-only object with nothing queued -- and the kill's end follows (review X-SEAMS-I, d4): one test of the error
  bit where `async::io<>` calls its write half and where `async::output<>` writes, before a write system call, the test
  of the kill itself out of line and cold (`detail::killed_with_nothing_queued`). Measured with Apple clang at the
  Release flags (`-O3`), against b798a338: on arm64 one `tbnz` on `io<>`'s path to its write half and one on
  `output<>`'s; on x86-64, cross-compiled, one fused `testl`/`js` on each, and the event read into a register before it
  is tested (one `movl`). The x86-64 layout is b798a338's: `io<>`'s read block falls through again -- the first form of
  the test laid it out of line, entered by a taken jump -- and `output<>`'s prologue saves one register again, not two
  (review X-SEAMS-J, d3: `[[likely]]` on the read, the test outlined). `async::input<>` writes nothing. GCC and MSVC not
  measured. A write call with an empty queue outside a kill tells `eos`, as 3.3.0 did. On Windows, a read of a datagram
  socket not bound yet is a would-block, as POSIX answers it: Winsock's `recvfrom()` answers WSAEINVAL there ("the
  socket has not been bound", MSDN), and a client read before its first send -- a kill, a restart under a pending
  `disconnect()` -- ended with 10022 (the Windows gate, run 48457700145; the fix by reading). WSAEINVAL's other causes
  there -- an unknown flag, MSG_OOB on a socket with SO_OOBINLINE enabled, a length of zero or less on a byte-stream
  socket -- are none of this read's, which passes no flag and reads a datagram socket; and the would-block does not
  spin, wepoll reporting readability for data received or a disconnect, which a socket with no address gets neither of
  (by reading). A write-only object whose socket was closed behind it and that its loop then kills ends with EBADF
  (WSAENOTSOCK on Windows), never the ENOMEM of a descriptor the backend could not watch:
  `AKilledWriteOnlyObjectWhoseSocketWasClosedBehindItEndsWithTheGoneError`. The dispatch whose write delivers the last
  of a `close_after_deliver()` drain under such an error ends with it too: it went to its end straight from the write
  and reported a last error no call of it had set (review X-SEAMS-F, m1) -- never over a failed write's own error, which
  is the one told (review X-SEAMS-G, d2) --, and its socket is closed, the drain's object ended by itself or not (d3). A
  dispatch the object refused for that error while retired protocols ended -- a destructor ran the loop -- is kept and
  handed back as itself once the ending is over; it came back as qb's `EV_UNDEF`, which carries the error bit too and is
  none. One refused under the object's read pass needs no keeping: the nested dispatch rewrites the event the object's
  own dispatch was handed -- its watcher's --, and the test after the read meets it (measured), so the return path's
  instructions (`protocol.h`) are the base's -- 3.3.0 had no protocol list. That test is one branch on the watcher's own
  event, its handling out of line: two loads, a compare and a branch on the success path of `async::input<>` and
  `async::output<>` against the base (clang 21 `-O2`, arm64, measured), nothing kept live across the read or the write
  (review X-SEAMS-F, d3). A `disconnect()` still pending at a `start()` -- a contract a debug build asserts -- ended the
  restarted object of a release build. Held by `AConnectedObjectWhoseSocketTheApplicationShutForSendingEnds` (red on
  macOS while EPIPE was one datagram's on every socket; under poll it reaches its send only since the dispatch serves
  the writability), `AnUnconnectedObjectWhoseSocketTheApplicationShutForSendingEnds` (POSIX: a socket connected, shut
  down for sending, then disconnected, which macOS answers `EPIPE`, measured; red while EPIPE was one datagram's on an
  unconnected socket), `AConnectedAfUnixObjectGoesOnWhenADestinationItNamedShutItsReceivingSide` and
  `AConnectedAfUnixObjectWhosePeerShutItsReceivingSideEnds` (Linux, the kernel's answers measured; the second asks its
  loop to write what `publish_to()` queued -- it never did, and never wrote it, the fifth pass's CI red),
  `AClientThatReadItsServersAnswerEndsWhenTheServerExits` and `AClientWhoseServerRestartedEndsAtItsNextSend` (Linux;
  pins on macOS, which ends there at `ECONNRESET`), `AConnectedClientWhoseServersPathWasUnlinkedStillReachesIt` (red on
  Linux at the sixth pass, by reading), `ASocketOpenedAgainForgetsThePeerOfTheOneBefore` (a pin on macOS),
  `AnObjectWhosePairShutItsReceivingSideEnds` and `AnObjectWhosePairShutItsReceivingSideEndsAtItsAnswer` (red on macOS
  before), `AClientConnectedToAnAfUnixServerThatExitedEnds` (Linux: at its first send now; macOS ended before),
  `ADatagramNamedToAPeerThatRestartedEndsTheObjectNeverWaitedFor` (Linux; review 6 m1's case, which dropped it),
  `AConnectedAfUnixObjectGoesOnWhenADestinationItNamedIsGone` (only the peer's own refusal ends the object),
  `AnObjectWhoseSocketPairPeerTookANameEndsWhenThatPeerIsGone` and
  `AnObjectWhoseSocketPairPeerWasAutoboundEndsWhenThatPeerIsGone` (Linux: a name bound after the adoption, and the
  abstract one a SO_PASSCRED sender is given at its first send),
  `AnObjectWhoseLaterNamedPairPeerIsAliveAndLostItsPathStillReachesIt`,
  `AnObjectWhoseLaterNamedPairPeerIsGoneWithItsPathEnds` and
  `AnObjectWhoseLaterNamedPairPeerIsGoneAndItsNameTakenEndsNeverReachingTheNewSocket` (Linux),
  `AnObjectThatEndsItselfInTheDispatchWhoseWriteMeetsItsPeersEndClosesItsSocket`,
  `ADrainWhoseWriteMeetsItsPeersEndIsToldThatEndAndClosesItsSocket`,
  `ADrainWhoseWriteTheSocketRefusesIsToldThatErrorAndClosesItsSocket`,
  `AKillUnderADrainWhoseWriteFailsKeepsTheWritesOwnError` and `AKillUnderADrainClosesItsSocket` (POSIX; each red at the
  eighth pass's commit), `AKillUnderAReadOnlyObjectWhoseHandlerEndsItClosesItsSocket` and
  `AKillUnderAWriteOnlyObjectThatEndsItselfAtItsLastWriteClosesItsSocket` (an `async::input<>` object whose handler ends
  it under the read pass that met the kill, an `async::output<>` object whose `on(event::eos)` ends it in the kill's
  dispatch; each red with the eighth pass's lines), `AKillUnderADuplexObjectWhoseHandlerEndsItClosesItsSocket`
  (`async::io<>`; red at e8a62bf7), `AStreamReadThatFailsUnderTheLoopsKillIsToldTheReadsOwnError` (red at the ninth
  pass's last commit) and `AKilledClientOfAnExitedAfUnixServerIsToldItsReadsErrorElseTheKills` (red there on macOS,
  where the read fails; on Linux the read meets no error, and the case holds the kill's),
  `AStreamsEndUnderTheLoopsKillIsToldACleanEnd` (POSIX; caught by a mutant that tells the kill's error),
  `AnIdleStreamObjectTheLoopKillsIsToldNoEos` and `AKillWhoseReadDeliversIsToldEosOnlyForWhatItsHandlerQueued` (POSIX),
  `AKilledWriteOnlyObjectIsToldEosOnlyForWhatWasQueued`, `AWriteOnlyObjectToldToDisconnectThenKilledClosesItsSocket`
  and, in `session-close-after-peer`, `ALingeringSessionTheLoopKillsIsToldOneEosAndTheKillsError` (each red at the tenth
  pass's last commit), `AStreamDrainWhoseWriteIsRefusedIsToldTheWritesErrorNotACleanEnd` and
  `AStreamObjectThatAnswersAndEndsItselfIsToldTheRefusalOfItsAnswer` (TCP; each red at e8a62bf7),
  `AnObjectConnectedBehindItsBackEndsAtItsFirstSendOnceItsPeerIsGoneAndClosesItsSocket` (POSIX; macOS `ECONNRESET`),
  `AnObjectOnOneEndOfASocketPairEndsAtItsFirstSendOnceTheOtherEndIsGone` (POSIX; macOS `ECONNRESET`),
  `AConnectedUdpObjectGoesOnPastThePortUnreachableItsSendsMeet` (POSIX),
  `AKillUnderTheLastWriteOfADrainEndsWithTheKillsErrorNeverAStaleOne` and
  `AKilledWatcherOfAValidPipeEndsWithEnomemNeverEnotsock` (red at the seventh pass's commit),
  `ClosingASocketShutsItDownForEveryHolderOfItsDescriptorButWithQbSdNone` (the limit pinned, and its way around),
  `AnObjectWhoseSocketTheApplicationShutForReceivingStillSends` (Linux; red before by reading),
  `AnErrorTheLoopReportsWithAReadThatWouldBlockEndsTheObject`,
  `AnErrorTheLoopReportsWithAReadThatDeliversEndsTheObject`, `AnErrorTheLoopReportsEndsAReadOnlyObject`,
  `AnErrorTheLoopReportsEndsAWriteOnlyObject`, `ADescriptorClosedBehindAReadOnlyObjectReportsEbadf`,
  `AnErrorTheLoopReportsUnderAReadOnlyObjectsReadPassEndsIt` and
  `AnObjectStartedAgainUnderAPendingDisconnectGoesOnInARelease` (each red on macOS before),
  `AnErrorTheLoopReportsUnderTheObjectsReadPassEndsIt` (green before, and green whatever is kept: it pins the rewritten
  event), the async bases' `WhatARefusedDispatchWasForIsKeptInFourBits` and
  `...AnErrorTheLoopReportedForALiveDescriptorWhileTheProtocolsEndedIsNotLost` (red before: the hand-back read, would
  block and returned), and `AnAfUnixServerGoesOnWhenOnePeerShutItsReceivingSide` (a pin on macOS, whose refusal is
  `EINVAL`; red on Linux before, by reading). `transport::udp::dropped_reads()` and
  `dropped_writes()` (new) count what was dropped each way. An empty destination names no address (`socket::sendto()`):
  a connected socket sends to its peer, where Linux and macOS refused the empty address (`EINVAL`, both measured;
  Winsock sent it). A connected socket answers what it read on every system: `udp::socket::write()` sends a datagram
  named to its peer unnamed when the system refuses a destination named to a connected socket (`EISCONN`, macOS and the
  BSDs), where the first answer ended the object -- one named to another destination is never sent to the peer. An
  AF_UNIX destination that names no path, what those systems report for every unbound socket, names the peer only of a
  socket that is bound to no path itself: one end of a socket pair answers the other, and a bound end never answers its
  pair for an unbound third socket. An AF_UNIX path names the peer as the system resolves it -- a C string, whatever
  length it was bound or is sent with: the whole of a `sockaddr_un`, `SUN_LEN()`, its octets and one NUL; compared as
  addresses, a server bound with a whole `sockaddr_un` was not the peer of a socket that named it through
  `endpoint::as_un()` -- on macOS every datagram named to it was dropped, on Linux its full queue was taken for a third
  socket's. An address a system reports longer than an endpoint holds is never read past. Linux
  reports one octet past a `sockaddr_un` for an AF_UNIX socket bound with the whole of `sun_path`, the NUL it appends:
  cut by that octet, the path is whole. XNU reports an AF_UNIX path past `sun_path` whole and copies what fits: no
  endpoint holds that sender, and it is never delivered under a prefix of its address -- `socket::recvfrom()` empties
  the endpoint and answers `ENAMETOOLONG`, `transport::udp::read()` drops the datagram and counts it, and
  `socket::local_endpoint()` and `peer_endpoint()` answer an empty endpoint for such an address. A sender reported with
  no address -- an AF_UNIX socket bound to nothing, on Linux -- leaves the endpoint empty, where it kept the previous
  sender's family and path under a length of 0; a report of an earlier send that the `EACCES` peek meets, which it
  consumes, is counted. `udp::socket::init()` and the conversions from `io::socket` turn both Windows reports off.
  `getSource()` is the last DELIVERED datagram's sender: neither a dropped datagram nor a read that would block moves it
  -- `socket::recvfrom()` set the endpoint's length from a length the kernel never wrote, `sizeof(endpoint)`, and
  `udp::identity`'s hash and equality read past the address. For a caller of `transport::udp::read()` or `write()`: a
  datagram longer than the room under the cap reads `ErrDatagramDropped`, no longer `ErrBufferLimitExceeded`, which a
  read still answers when the buffer already holds more than the cap; `MaxDatagramSize` keeps 65507, the largest
  datagram `transport::udp` sends. The async components' branches are compiled for datagram transports only: a stream's
  read and write paths are unchanged, and nothing of the pass asked of the loop is compiled for one, nor on Windows.
  52 cases pin it -- 85 with the nine and the twenty-four of the next two entries --
  (`qb-io-test-system-datagram-own-errors`: seventy-eight of the 85 run on Linux, forty-eight on Windows, fifty-four on
  macOS -- the AF_UNIX ones are Linux's but a socket pair's, a
  peer named under another length, a write pass that ends with its object and an object's own `write()` that throws,
  every POSIX system's, and a bound pair's third socket, a path past `sun_path`, a full peer's `ENOBUFS` and a full
  connected peer's drop, macOS's; the ICMP ones Windows', a connected socket's report of an earlier send POSIX's; a
  transport neither copied nor moved, the next entry's nine and twenty of the twenty-four after them, every system's),
  and
  `transport-datagram`'s oversized
  read reads the new answer -- each red on the tree before it, or held by a mutant of the change, on Linux and on
  Windows, but for what one system alone shows, and for the
  transport's copy and move, which it never had (the case pins what its base alone forbade). A peer named under
  another length is macOS's to show at every send named to it (qb's macOS lane, under a mutant of the comparison);
  Linux meets that comparison for a full peer, red there. A connected
  socket's empty destination is red on Linux and on macOS (a red branch of qb's macOS lane), and Winsock sent it. Its
  answer to its peer, and a socket pair's, are macOS's alone, the one system that refused them (qb's macOS lane), with
  their guards: a datagram named elsewhere, the peer's port at another address, an unbound third socket's answer, never
  sent to the peer. A sender no endpoint holds is macOS's. The reports Linux delivers a connected socket beyond a port
  unreachable, a security module's refusal and a report the `EACCES` peek consumes are witnessed by no case: a loopback
  produces none of them. Of the four destinations the refused-sends cases write -- another family, a port 0, a
  broadcast, none --, a server bound to the loopback is refused all four on Linux, and all but the port 0 on Windows and
  on macOS, which send it; a server bound to every address is answered the same on Linux and on Windows, and refused all
  four on macOS, which chooses such a socket's source before it sends and refuses another family's address (`EINVAL`)
  and a port 0 (`EADDRNOTAVAIL`) there -- each measured, and each error asserted on Linux and on macOS where it does not
  depend on the host's routes (a broadcast's does: `EACCES`, or `ENETUNREACH` for a server bound to every address with
  no route to it on both, `EHOSTUNREACH` or `EADDRNOTAVAIL` on macOS), none on Windows, where which error is not
  measured.

- **A UDP object's own `publish()` queues no empty datagram, and a datagram transport that is closed forgets the
  datagram it was building (Huly QB-1284).** Huly QB-304's guarantee -- a refused first append leaves no empty
  datagram to send -- did not hold through an async object's `publish(x)` / `object << x`. `transport::udp`'s proxy
  removed the record of the datagram it refused whole (past `MaxDatagramSize`, or the write-buffer cap), and
  `async::io<>::publish()` / `async::output<>::publish()` then named `out()` a second time, to return it -- which, on a
  datagram transport, begins a datagram when none is pending: a record with no payload was queued, and an EMPTY
  datagram was sent to the destination. The same `out()` was what a publish returned when it REFUSED its operands --
  an object that has ended or is ending, a queue at its write-buffer cap (`buffer_overflow`) with no datagram under
  construction: a handler that called `disconnect()` and then published sent its peer an empty datagram in the
  dispatch that ended the object, and the record of a publish made to an object that had ended, or that the cap
  refused, left when that object was started again. `publish()` now names `out()` once, after its admission checks,
  appends its operands to that and returns it, and begins nothing for a publish it refuses (`transport::udp` hands
  its proxy as it stands). And a datagram that was being built (`out() << x`, not yet written) is forgotten with the
  queue that `transport::udp::close()` empties (new: it hides `stream::close()`, which is not virtual). The place of
  that datagram outlived the queue: on the transport opened again, the next `out() << x` with no `setDestination()`
  nor datagram read in between -- an object whose destination is set once -- took what lay there in the emptied
  buffer for its record. Measured on the tree before: with "abc" being
  built at the close, that append threw `std::bad_alloc` -- the padding of the remembered record released from an
  empty queue --, and `write()` then sent "abc", the datagram the close had dropped; with eight octets, which have no
  padding, nothing threw: the octet went to the front of the buffer, the queue held eight octets and no record,
  `write()` sent the remembered datagram with the octet that followed it -- past the buffer's allocation when that
  datagram ended there, a heap over-read sent to the peer (AddressSanitizer's report, and nine octets received in a
  Release build) --, and an async object made a write at every loop pass, each dropped, its queue no longer reading
  empty. Reaching it takes an application's `close()` of a transport with a datagram begun and not yet written, the
  transport opened and appended to again with no `setDestination()` nor datagram read in between; a teardown of the
  async layer never did it -- `dispose()` leaves the queue as it is. A stream object's `publish()` compiles to the
  same code as before (two translation units compared, over TLS and over TCP). Nine cases pin it, on every system:
  each red on the tree before it, on Linux and on Windows, and held by a mutant of the change.

- **A UDP datagram is what is appended for one destination between two seals -- for an async object, what ONE publish
  EXPRESSION appends -- and it leaves whole or not at all; an object whose write buffer has no room for it ends with
  `buffer_overflow`; an expression that queued nothing asks nothing of its loop (Huly QB-1284).** `transport::udp` had
  no rule for where a datagram ends. An operand an append refused -- past `MaxDatagramSize`, or past the write-buffer
  cap -- was left out of a datagram that went on without it: `publish("head-", <too long>, "-tail")` sent
  "head--tail", and the answer of examples/02-io/04-udp.cpp, `*this << "Response to: " << text << Protocol::end`, sent
  the prefix and the end with no text when the text was too long. An operand that threw part-way -- qb's own
  `qb::json` with a string that is no UTF-8 -- left a record whose sizes no longer described the queue: an EMPTY
  datagram was sent, then octets no record described, on which an async object spun or ended; with a datagram under
  construction the queue's beginning moved past its end. And a datagram had no end in time: the answer to the next
  request of the same peer, while the head was kept for a would-block, went into the previous answer's record -- two
  answers in one datagram, or the second lost to `MaxDatagramSize` --; under backpressure every publish to one
  destination went into the last record; and what was built before an object ended went out glued to what it
  published once started again. Through the transport alone (`out() << x`), a datagram is now SEALED by every
  `write()`, whatever it sends or keeps -- the caller's boundary --; by a `read()` that delivers a datagram -- the
  answer to it begins its own, even to the same peer --; by `setDestination()` to another destination (the same one
  never seals: with an empty queue it did); by a `publish_to()` that queues and by `close()`. On an async object
  (`async::output<>` / `async::io<>` over `transport::udp`: `udp::server`, `udp::client`) a datagram is what ONE
  publish expression appends -- `*this << a << b << end;`, `publish(a, b) << c;`, `publish() << a << b;` -- or one
  builder held by name during its scope (`auto &&d = publish(); d << a; d << b;`): two statements, two events, two
  handlers are two datagrams, whatever the loop does between them. `publish` there is the async base's: `udp::server`
  and `udp::client` bring it into their scope (`using io<_Derived>::publish;`, as `async::tcp::client` does) -- both
  their bases declare the name, the transport its `publish(data, size)`, and every unqualified `publish(...)` in a
  server's or a client's own members was an ambiguous lookup, whatever its arguments --, and a class of an
  application's own over an async base and the transport writes that using-declaration itself (`*this << a`, a member
  of the async base alone, compiles everywhere). The transport's is then spelled
  `qb::io::transport::udp::publish(data, size)` -- from `qb::`: the name before a `::` is looked up among namespaces
  and types alone, so `transport::udp` names the transport only where `qb::io` is in scope (inside it, or behind a
  `using namespace qb::io;`), which a class of an application's is not --, and a datagram component's `publish()`
  REFUSES at compile time two arguments that read as it
  -- a pointer to `char` and an integer that is no character type nor `bool`, or an unscoped enumeration:
  `publish("abc", 3)` would be a datagram of two operands, "abc3", never three octets --: write `publish() << text <<
  number`, or `*this << text << number`, for the two operands (through the async base named, `static_cast<io<D>
  &>(*this).publish("abc", 3)`, the pair compiled as two operands, and is refused the same; a stream component
  compiles what it did). A text and a CHARACTER, or a `bool`, read as no count: `publish("PONG", Protocol::end)` --
  the end byte of qb's own line protocols is a `char` --, `publish(text.c_str(), '\n')` and `publish("on=", true)` are
  two operands, on a datagram object as on a stream's (`signed char` and `unsigned char`, the `int8_t` / `uint8_t`
  lengths, are integers, and refused; `char8_t` and `wchar_t` are read as characters where the dialect has them as
  types -- the header compiles under `-fno-char8_t` / `/Zc:char8_t-`, where the first is no keyword, and under MSVC's
  `/Zc:wchar_t-` the second is `unsigned short`, a count, refused: each of those dialects is compiled with the tests
  by every compiler that has its switch, and `wchar_t` is told from `unsigned short` by the type itself, no compiler's
  macro). The
  expression begins by sealing what was open (a
  raw `out()` build left by a handler) and ends with itself; the object's end and its `start()` seal too. A datagram
  leaves whole or not at all: an operand refused -- past `MaxDatagramSize`, past the cap, or once the object ends --
  or a throw -- an operand's own, or anything that unwinds the expression or the builder's scope (`*this << a << f()`
  with `f()` throwing) -- removes it WHOLE, the operands after a refusal in it refused (`EMSGSIZE` for the
  transport's refusals; a throw rethrown once it is removed); nothing else is touched -- the datagrams before it are
  complete and leave, and one bad message never takes another with it. This replaces Huly QB-304's contract for an
  operand ("the queue as it was") with one for the datagram: as it was before the datagram began. A refusal for the
  write-buffer cap ends the object (`buffer_overflow`) for EVERY operand of an expression, chained ones included -- as
  for a queue already at it, and now for the record `publish()` with no operand would begin past it (it began one up to
  a header past the cap, and what was appended to it was refused in silence) --: before, an operand the queue had no
  room for was refused, nothing followed, the object stayed connected, and so did every publish after it until the
  queue drained; and an operand chained to `publish()` passed no admission at all. Past `MaxDatagramSize` the object
  goes on. A datagram object's `on(message)` handler that throws (Huly QB-1283: the object goes on) has a raw build it
  left open cut, never sent in part; a raw build another handler leaves when it throws is sealed by the next seal and
  leaves. An expression asks its loop for writability for what it took and is still queued, never for the size of the
  queue nor for an empty one -- for what a seal not its own (`publish_to()`, another destination, a `write()` in a named
  builder's scope) completed of it too, which no later cut removes, whether the expression then ends well or unwinds;
  and for a datagram the seal at its beginning completed: a raw build, or the head of an expression one of its operands
  interrupted, which nothing else asks for --; never for a datagram it cut (no write pass, no `event::eos` for it) --
  whatever cut it: a refusal, or the throw of an operand's put, after which the builder holds nothing taken and refuses
  what follows, the throw caught in a named builder's scope or not --, and never of an object that is ending
  (`async::output<>`'s writability starts its watcher, which would drop the end's event): a publish asked for
  writability before it looked at its operands, and an `eos` was handed for output that never left. A publish
  expression must not contain a `co_await`, nor an operand that runs the loop (a nested `run()`,
  qbm-redis's `Redis::await()`): its datagram may be split where the loop ran -- the head leaves alone, what follows is
  a datagram of its own, and nothing of it stalls --, and a coroutine frame destroyed at that suspension ends the
  expression as a normal one, its head leaving, unless another exception unwinds as it is destroyed, which cuts it (the
  object must outlive the frame). A build without NDEBUG checks the rule: the builder asserts, at each operand and at a
  normal end, that no pass of its loop ran since the expression began -- a debug aid keyed on the loop's iteration
  count, no guarantee (a pass a core's cadence makes without the loop is not seen, so under a `VirtualCore` the same
  misuse may stop one run and pass another, as a poll fell inside it or not; an end by unwinding is not checked); the
  count each builder began in is kept outside it, in a table of its thread's (sixteen builders alive at once, past
  which one goes unchecked), so that NDEBUG changes no layout and a release build compiles nothing of the check -- no
  function and no table, on any of the four compilers --, and a program whose translation units disagree on NDEBUG is
  never stopped for it: a builder is checked against its own pass, or not at all -- whichever unit's constructor,
  `operator<<` and destructor the linker kept for it: a constructor compiled without NDEBUG marks the builder it keeps,
  every constructor clears the mark, and the check reads the table for a marked builder alone (the mark is a bit of an
  octet the builder had: 24 octets in every build mode, and no instruction more in a release build -- counted, g++ 14
  and clang 19).
  Await into a local first, `auto v = co_await f(); *this << a << v;` -- and on an object that reads (`udp::server`,
  `udp::client`), whose every read that delivers makes its sender the destination, save the source before the await, or
  the answer goes to the sender of the LAST datagram read: `auto to = getSource(); auto v = co_await f();
  setDestination(to); *this << a << v;` -- `to` a copy (`const auto &to` names the object's own source, which every
  read rewrites), and the object's destination from then on, until its next read that delivers: what a timer or another
  coroutine publishes meanwhile goes to `to`; where the destination must stay what it is, `publish_to(to, data, size)`
  then `ready_to_write()`. And `pipe<char>::put<qb::json>` writes the whole value or nothing, on every
  transport: what it wrote before a `dump()` threw is taken back, the exception rethrown -- a stream's peer read a frame
  cut in the middle. The transport-level calls end nothing: `out() << x`, the transport's `publish(data, size)` and
  `publish_to()` answer `EMSGSIZE` / `nullptr`; and `publish(data, size)`, `publish_to()` and a raw `out()` build ask
  nothing of an async object's loop, as before. What a HANDLER queues through them leaves all the same: the write
  half that follows the dispatch of a message writes one datagram, and now watches writability for what it left --
  one datagram a pass, until the queue is drained --, where a handler that queued two datagrams or more had the first
  written and the others left with no asker, until the object's next read: for ever on a server nobody else writes to
  (so before 3.4 too).
  A handler that answers ONE datagram pays nothing for it: the loop passes of one request execute no instruction more
  than they did (about 1880 through `*this << x` and 1590 through `publish(data, size)`; callgrind, g++ 14 -O3 -- two
  runs read 1882 and 1876, 1590 and 1584: the count moves by six instructions with the run, the same six on the code
  before and after, never between them).
  Outside the dispatch of a message -- a timer, another object's handler, an object that only writes -- nothing asks
  for them: `ready_to_write()` after them sends what they queued; an expression after them asks for what it takes
  itself, and for a raw build only when it finds it open. The place of a datagram under
  construction is believed only while a record fits there in the queue, so the base's `close()` reached through
  `stream<udp::socket>` (it is not virtual) and the base's raw buffer leave nothing of it behind once they have emptied
  the queue -- they seal nothing: a datagram cut before stays refused until the next seal --; they left that place, and
  the next append took `std::bad_alloc`, or left a queue with no record. And `transport::udp::close()` withdraws, on
  POSIX, what the async object had asked of its loop for the head of the queue: the later try of a datagram kept for a
  would-block stayed armed, and fired after the close. A write-only object (`async::output<>`, on every transport) that
  is stopped writes nothing of what is published to it until its `start()`: once an `event::eos` had left its watcher
  watching nothing, its `publish()` and `ready_to_write()` STARTED that watcher again for writability, and the stopped
  object wrote (`async::io<>` keeps a stopped watcher's mask, and was not affected).
  **Behaviour change (datagram objects):** a datagram built across several statements -- `*this << header; *this <<
  body;` -- is now several datagrams: build it in ONE expression, `*this << header << body;`, or one named builder,
  which is one datagram while nothing else touches the object's datagram during its scope (another expression or
  builder, `publish_to()`, another destination or a `write()` seals it; a raw `out()` append goes into it). And
  `operator<<` and `publish()` of a datagram object return the datagram as it is built (an internal
  `async::detail::datagram_builder`, neither copied nor moved), no longer the component nor its raw output: `auto &&r`
  and `auto r` hold it by name as `publish()` returns it, `const auto &r` too -- it takes no `<<` and delays the
  builder's end, its writability and the cap's end, to that scope's end --, `auto &r = *this << x;` does not compile,
  and past a second `<<` (`auto &r = *this << x << y;`) a name binds a builder that ended with its statement; and
  `publish(x) << y` admits `y` as it admits `x`. Each operand goes to the datagram's own `<<`, which the transport's
  pipe writes: a statement of operands the pipe writes -- text, numbers, a CONST `pipe<char>` at any position, a
  `qb::json` -- compiles as it did and is one datagram, and a non-const pipe or a pipe rvalue first, ambiguous before
  on every compiler, compiles now and is one datagram too. An application's free `operator<<` TEMPLATE for its own type
  (`template <class S> S &operator<<(S &, T const &)`, found by ADL) no longer serves a datagram object: for a const
  operand that comes FIRST it receives the OBJECT -- written `return s << a << b;` it no longer compiles (the builder
  is no `S &`), written as statements it publishes a datagram a statement --, and a const operand anywhere else does
  not compile on g++, clang and clang-cl: the call is AMBIGUOUS, with the builder's own `<<` where the template can
  take the builder (`publish(x)`, a third operand on) and, inside the transport, with the pipe's where it cannot
  (`publish() << x`, a second operand: the builder there is a prvalue, which binds no `S &`). MSVC 19.51 reports
  neither: it takes the application's template in the first case -- the operand goes into the one datagram -- and the
  pipe's own `operator<<` in the second, whose generic `put` formats with `std::to_string`, which has no overload for
  the type (C2665). A NON-const operand first was ambiguous already, as on a stream object; anywhere else (a later
  operand, `publish(x)`, `publish() << x`) the builder's own `<<` or the pipe's binds it better than the template's
  `T const &`, and the pipe's generic `put` fails in `std::to_string` -- on the four compilers alike. Give the type a
  `qb::allocator::pipe<char>::put<T>` specialization instead (qb's own hook, `qb::json`'s), which every position
  takes on the four compilers, or format the value first, `*this << to_string(x)`. That put -- an operand's PUT, what
  writes it into the queue -- appends to the pipe it is given and must not touch the object it is put into: no publish
  to it, no raw `out()` append, no `publish_to()`, no other destination, no `write()`, no read, no `close()`. While a
  put runs the datagram's record has no padding and its sizes are not written yet; a seal made there left the append
  writing them where no record is (`begin() + SIZE_MAX`: UBSan's report on develop as published and before this), a
  `write()` sends a record that describes no datagram, and an append nested in it counts its own padding as payload.
  A build without NDEBUG now asserts it WHERE the touch is made -- each member that touches the datagram asks whether
  a put into its transport is running on the thread (a chain of the puts that run, kept outside the transport: no
  member of the object, no layout NDEBUG changes), so a raw append and a touch that a throw follows are stopped too,
  and so are a put into one object that publishes to another whose put touches the first, and a put that feeds the
  very builder it is put into once the object has ended or its queue is at the cap: that publish is refused, and the
  refusal cuts the datagram under the put (a `read()` from a put is stopped when it delivers a datagram; one that
  delivers nothing touches nothing) --; a release build checks nothing -- a
  check there costs every append two to eight instructions (counted, g++ 14 and clang 19), and the chain none: the
  same instructions executed with it as without --, and the misuse is undefined behaviour. An operand's EVALUATION may
  do all of that: it runs before the append, and the seal completes what the expression took. A derived class's
  `operator<<` that forwards to its base's (as qbm-http's HTTP/2 session does over TCP) publishes a datagram an
  operand on a datagram object. A stream component's `operator<<` and `publish()` return what they returned, and the
  builder changes none of their code (two translation units compared, over TLS and over TCP).
  `async::buffered_io<>` says in its header what it always required of its derived type: an `out()` that is a plain
  buffer.
  What the rule costs, counted (callgrind, g++ 14 -O3, the same probe and commands on develop as published, 4401d31df):
  an admitted publish expression of a datagram object executes 28 to 102 instructions more -- `object << x` 291 through
  `async::output<>` (239 on develop) and 297 through `async::io<>` (240), `object << a << b` 443 and 437 (405, 409),
  `publish(a, b)` 443 and 438 (369, 370), `publish() << x` 329 and 329 (227, 229), whose operand passes the admission
  now. Develop as published is not the tree this rule was written on: the 3.4 lots between them (unpublished when
  counted) made the same shapes 24 to 52 instructions cheaper, so the rule's own share is 63 to 128 instructions a
  shape. About 52 of them, in every expression, are the two `std::uncaught_exceptions()` reads that tell the end of an
  expression from its unwinding (libstdc++'s, out of line, through its thread-local exception globals): the read at the
  construction is what lets a datagram built in a destructor that runs during another exception's unwinding leave whole
  -- read once, at the end, it would take that end for an unwinding and cut the datagram --; the rest is the builder's:
  the admission of each operand, the seal at its beginning and at its end, what it took and where (develop read no
  exception count). A raw `out()` that begins a datagram executes 87 instructions (92 on develop), `out() << x` 196
  (195). As TIME (Google Benchmark 1.9.5, a write-only object on the IPv4 loopback, WSL2, one processor held, three
  copies of each binary run in a seeded random order, 108 runs a side, against develop as published): an admitted
  `object << x` of 16 octets alone -- the benchmark's own clock reads around it measured apart and taken off (167 ns a
  pause and a resume, on both sides) -- costs 5 to 11 ns more than develop's. Three campaigns read +5.3 ns (26.8
  against 21.6; the nine pairs of copies +4.0 to +6.8), +5.7 (27.9 against 22.2) and +10.9 (29.2 against 18.3), the
  third with one benchmark more in the measuring program -- and with both sides built with functions, loops and jumps
  aligned on 64 octets, +6.6, +6.1 and +9.5: the aligned family moved with the measuring binary as the plain one did,
  so the alignment rules nothing out. The figure is a difference of two readings near 190 ns each, of code that is
  header-only and compiled IN the measuring unit -- one benchmark more changes what the compiler inlines there, on both
  sides: it is the measured binary's as much as the library's. What does not move is the count of instructions above.
  64 publishes in a row: 28.4 ns each (develop sends those 64 as one datagram: no batch to set beside them). With its
  write pass and the peer's read -- a datagram's whole way -- 1693.6 ns against 1678.3 (+15.3 ns, +0.9 %; the copies of
  a side within 0.75 %), aligned +13.0 ns (+0.8 %); the two later campaigns read -6.3 and +48.7 ns (aligned +24.1 and
  +37.4), the copies of a side within 0.5 to 2.3 % of each other: the whole way moves with the measuring binary as the
  publish does, and what is not the publish lies in the write pass and the read, which this measure does not split --
  develop as published differs from the tree it measures in the other 3.4 lots too. Those times are against develop as
  published, as the first instruction counts are: against the tree the rule was written on -- the lots of 3.4 before
  it, where the rule's own share is the 63 to 128 instructions above -- a publish was last timed with the harness's
  clock reads on both sides, 193.0 ns against 188.8 (+4.2 ns). And they are Linux's, g++ 14: Windows is not timed yet
  -- there `std::uncaught_exceptions()` is a call into the runtime, twice an expression. A stream object compiles to
  the same code but for the stopped object's test (two translation units compared: over TCP identical, over TLS ten
  functions of 567 that inline `output<>`) -- and, on a transport that is not TLS, for the write half's watch of the
  entry below, a change of its own --: a publish that starts its watcher for writability executes 234 instructions
  (233 on develop; seven more than on the lots this rule was written on), one that finds it watched none more. MSVC
  19.51 inlines `object << x` into its caller -- the construction, the operand's admission, the end --, the
  transport's append, the cut and `watch_writability()` called out of line; clang-cl inlines the construction with its
  operand and calls the end out of line, for both bases. The end by unwinding, and the writability asked for what an
  expression's beginning completed, are out of line everywhere.
  198 cases pin it in the datagram source -- 191 run on Linux and 121 on Windows, by count, 156 on macOS, measured
  (`--gtest_list_tests` of each part's binary, a Debug and a Release build alike), nine of them death tests in a build
  without NDEBUG; those that built one datagram across several statements changed deliberately (two statements are two
  datagrams) --, in THREE binaries of that one source, a part of its cases each (`datagram-own-errors`,
  `datagram-expression`, `datagram-loop`: 126, 40 and 25 on Linux, 92, 40 and 24 on macOS, 57, 40 and 24 on Windows):
  the cases wait on purpose, and one binary ran them in about a minute, half the system tier's
  timeout; five in `datagram-spellings`, a build witness -- every spelling of `publish` the texts give, written in
  the members of a `udp::server`, of a `udp::client` and of an application's own class, a text and its protocol's end
  byte in a server of lines, the transport's `publish(data, size)` spelled short where `qb::io` is in scope, and the
  pairs refused and accepted, as `static_assert`s --, whose pairs are compiled again with every build in the dialects
  that lack a character type (`tests/io/system/udp/dialects`: two units compile-only, an OBJECT library a dialect,
  under `-fno-char8_t` on g++ and clang, under `/Zc:char8_t-` and `/Zc:wchar_t-` on cl and clang-cl -- the switch asked
  of the compiler first, and ALONE: `check_cxx_compiler_flag` answers no where its try-compile fails or prints a line
  one of CMake's patterns matches, and that try-compile is given the tree's global flags, so that
  `-DCMAKE_CXX_FLAGS=-falign-jumps=64` under clang, the performance
  protocol's flag, or `-Wstrict-prototypes` under g++ read as the switch refused and stopped the configure of a
  healthy toolchain; the probe is given none of those flags and is compiled without linking. A check that fails on
  one of those compilers, or Apple clang, fails the configure, where a warning that no lane reads left the lane green
  without its witness -- and it says that the check failed, never that the compiler refuses, names the log of the
  try-compile with the line to look for in it, the way through once that log is read, `-D<the cache entry>=ON`, and
  the ways to ask again, `-U<the cache entry>` or `cmake --fresh` (or, where a toolchain file, a file CMake includes
  around `project()` -- `CMAKE_PROJECT_INCLUDE`, `CMAKE_PROJECT_INCLUDE_BEFORE`, `CMAKE_PROJECT_<NAME>_INCLUDE` and its
  `_BEFORE`, `CMAKE_PROJECT_TOP_LEVEL_INCLUDES` -- or a project that includes qb sets the entry itself, that it is to be
  changed there);
  any other compiler is named at configure
  time);
  one in
  `datagram-mixed-ndebug`, a
  binary two of whose units are
  compiled in a mode of their own, one without NDEBUG and one with it, whatever the tree's (each says it in its
  source, before its first header): a builder the Release unit makes where a builder the Debug unit made left its
  entry is not stopped -- the test reads first, in three child processes, what the toolchain made of the two units,
  and SKIPS, saying what it read, where that is not the program it names, a skip CTest reports as Skipped, never as a
  pass -- and a probe that fails, or whose child anything but the builder's own check stopped, is a failure, never a
  skip (g++ 14 gives the program, and MSVC in a Release tree, and clang 19 and clang-cl once their inliner is asked
  for more on that one unit -- an option asked of the compiler first, alone as the switches are (under the same
  `-falign-jumps=64` the check answered no for the user's flag, and the unit lost its option): a clang whose check
  fails builds the unit without it, and the test skips; MSVC in a Debug tree, where nothing is inlined, does not: the
  test skips there) --; two
  cases of
  transport-datagram changed deliberately (QB-304's contract for an
  operand is the datagram's now), three in async-bases-framing (the stopped write-only object; a stream object's pipe
  operand, const and not), three in json-pipe (a value whose put throws, one whose put compacts and grows the pipe
  before it throws, and a json streamed into a class whose `operator<<` is its base's member), one in session-json
  (`*this << j` over TCP) and a qb-core suite, actor-udp-datagrams (an actor that is a UDP object publishes one
  datagram an event of one core pass); every change is held by a mutant or by a build that fails without it.
  The per-backend matrix (`-DQB_IO_EV_TEST_BACKENDS`: epoll and io_uring on the Linux rows of the `cmake` lane, and now
  select and poll on its macOS row, whose default backend is kqueue) runs the binaries whose cases run, on the loop, an
  object that moves its watcher to writability and back -- a datagram object or a QUIC endpoint --; of the binaries of a
  datagram socket: `datagram-own-errors`, `datagram-expression`, `datagram-loop`, `datagram-spellings`,
  `text-session-loopback` (its UDP cases), `quic-endpoint-loop` and `quic-native-alloc-failure` -- the last two on the
  macOS row alone, the one that builds QUIC, each gated by its REQUIRES as its base is (`tests/io/system/CMakeLists.txt`
  says why each other is out; `quic-handshake` and `quic-endpoint-static-exit` run endpoints on the loop and move no
  watcher of theirs to writability, measured on macOS by a select backend that tells each move; `close-after-peer`, in
  for another reason, runs a datagram object too). Run on macOS by hand: each passed 10 runs in 10 under kqueue, select
  and poll, with `event-loop-lifecycle`'s backend guard green in the same runs -- the guard holds its own variant to its
  backend, not every member's: a member's variant whose loop came up on another backend still passes; with the select
  backend's poll planted to abort, each aborted under select, and `transport-datagram`, `udp-datagram` and
  `socket-options` passed -- they run no loop. On the six Linux rows of the `cmake` lane, the variants of the four
  datagram binaries under epoll and io_uring: green, but one case of `datagram-own-errors` under io_uring, whose bound
  counted epoll's writes alone (16 where 10 were allowed, on every row) -- the bound now counts io_uring's one write
  more each refused try (see Changed); and, in the CI probe of the fourth pass, every row green with every member's
  variants, the macOS row's matrix (then kqueue, select and poll) adding about a minute to its job; Windows: not run.
  What a backend changes for an object, measured on macOS (review X-SEAMS-H, d5): a connected AF_UNIX datagram client is
  told of its server's exit by a READ (`ECONNRESET`) at once under select and poll, not under kqueue, which reports no
  readability for it -- there, as everywhere, it is told at its next send.

- **A datagram object that ended itself sends again on the socket it kept (Huly QB-1284).** A UDP object that ends
  itself -- `disconnect()`, a queue past its cap -- keeps its socket: there is no stream to end and no peer to close
  after. 3.3's teardown shut that socket down for sending all the same (read in 3.3.0's lines, not run there), as it
  shuts a stream's down so the peer reads its end -- which tells nobody anything for a datagram socket. What a user
  meets: on Linux, a UDP client that `disconnect()`s and is started again on its socket never sends again -- its first
  write fails and ends it a second time --; on macOS the same for an object whose socket is connected to its peer; on
  Windows, by reading MSDN (not run), as on Linux: Winsock takes the shutdown of an unconnected socket too, and the next
  send answers `WSAESHUTDOWN`. Measured with the fix undone, on macOS (kqueue): a socket CONNECTED to its peer takes the
  shutdown, and the object started again on it ends at its first write, nothing sent (an `async::io<>` client ended by
  `disconnect()` or by its queue's cap, an `async::output<>` object, an AF_UNIX client; an `async::input<>` object's
  socket refuses a send, `EPIPE`); an unconnected socket refuses the call (`ENOTCONN`, measured on the system call
  itself) and its client sends again. On the six Linux rows of the `cmake` lane, with 3.3's `end_transport` lines, the
  connected client and the unconnected one both ended again at their first write: Linux marks an unconnected UDP socket
  shut down for sending (that red) while its call answers `ENOTCONN` (read in `inet_shutdown()`), and an AF_UNIX
  datagram socket, connected or not, while it answers 0 (`unix_shutdown()`, read, not run). On the 3.4 tree, with the
  fix undone, each of them ends again at its first write: `EPIPE` is the socket's (see Fixed). A datagram transport is
  now kept AS IT IS (`detail::end_transport`, `keep_descriptor`), whatever its socket type. Kept: by an object that
  ended itself on a socket nothing refused. A socket the system refused for good in the dispatch that ended the object
  -- a write or a read that failed for the socket, the loop's kill -- is shut down and closed, as at every end a socket
  error makes, whoever ended the object (a handler that answered, then called `disconnect()`; a `close_after_deliver()`
  drain), and its error is told beside the object's own reason: started again, that object finds its transport closed,
  and `start()` does nothing, where 3.3.0 kept that socket, shut it down for sending, and ended the restart at its first
  write (review X-SEAMS-G, m1). The rule is the async base's, so it holds on a STREAM object too, relative to 3.3.0
  (review X-SEAMS-H, m2): a `close_after_deliver()` drain whose write the socket refused did not deliver, and is told
  that write's error (`EPIPE`...), where 3.3.0 told a clean end -- reason 0, no error, its output still queued --; a
  handler that answers, then calls `disconnect()`, its answer refused, is told its reason and that error, where 3.3.0
  told its reason alone (both measured over TCP); output published to a lingering session ends it with that write's
  refusal (`EPIPE`) where it ended clean -- measured over TCP, and over TLS, whose OpenSSL refuses that write with no
  system call: the error is cleared before the write, and none of its own is the refusal (review X-SEAMS-I, m1: an
  earlier call's error was told, "Operation timed out" in the suite's own shape, or a clean end; `tls-close-notify`'s
  `ALingeringSessionPublishedTo...` cases) --; and a standalone object's connection is closed at once, where 3.3.0 kept
  it half-closed in the object (review X-SEAMS-I, d2). A lingering session asked for a write pass with nothing queued --
  `ready_to_write()`, a `publish()` with no operand -- writes nothing, watches readability alone and is told no second
  `eos`, where 3.3.0 told one at every pass of its loop and woke the loop at every pass until the linger ended (review
  X-SEAMS-J, m1: 84 in 100 ms, measured over TCP; `session-close-after-peer`'s two `ALingeringSession...NoSecondEos`
  cases and `tls-close-notify`'s, red over 7168fecb's library). An application that reconnects on a disconnect's
  `error_code` now reconnects after a drain its peer cut short; no source of qbm-http, qbm-pgsql or qbm-redis reads a
  disconnect's `error_code` or `system_error()`. What declares a datagram transport, `has_reset_on_pending_read`,
  therefore means
  "kept as it is" too: a STREAM transport of an application's that declared it -- 3.2 documented it as a generic hook --
  was shut down for sending since 3.3, its peer reading EOF; it no longer is, and its descriptor stays in the object, no
  FIN sent, until the object closes it or is destroyed: a stream transport must not declare it.
  `qb-io-test-system-datagram-own-errors` holds the keep with six objects, each ended by itself and started again on the
  SAME socket -- its descriptor, where it is bound, the IP_TTL set on it before the end and, where the system gives one,
  its inode (an AF_UNIX socket's on macOS, every socket's on Linux, read; an IP socket's is 0 on macOS, measured, and
  Windows has none: the IP_TTL alone tells there) -- before the end and again after the restart: a socket opened anew
  and bound again to the same port passes the first two --, sending from it and, for an object that reads, reading
  there, the socket then reporting nothing to read: a client with a destination set (green on macOS before; red on those
  six Linux rows); a client connected to its peer ended by `disconnect()` and one ended by its queue's cap, a write-only
  and a read-only object over a connected socket, an AF_UNIX client (POSIX), each red on macOS with the fix undone
  (`disconnected_events` 2, nothing received; the read-only object's send refused). A seventh case holds
  `detail::end_transport()` alone, given a socket type that shows no `release_handle()` and the bound of a datagram
  object that ended itself: the socket reports nothing to read and sends after it (red on macOS with the fix undone:
  `EPIPE`). Green with the fix on macOS: under kqueue, select and poll in Release (the per-backend matrix), under
  ASan+UBSan and TSan with kqueue; and on the six Linux rows of the `cmake` lane under epoll and io_uring (the CI probe
  of the fourth pass); not run on Windows.

- **An answer a stream session's handler builds through the raw `out()` leaves whole when the socket takes part of
  it (Huly QB-1284).** The write half that follows the dispatch of a message writes what its handler queued in ONE
  `write()` -- a stream's write is one send. For an answer built through the raw `out()` -- neither `publish()`
  (`*this << x`) nor `ready_to_write()`, which watch writability at once -- nothing watched writability: when the
  socket took PART of it (an answer past its send buffer), the rest stayed queued until the connection's next read --
  for ever from a peer that reads its answer before it sends anything more --, and a `close_after_deliver()` asked at
  the end of that read (`on(event::eof)`) delivered nothing more until the peer wrote again or left (3.3 and develop as
  published the same, those two shapes run there: a would-block watched, a partial send did not; a TLS session's write
  pass watched already). A handler that suspends its reading (`pause_reading()`, new in this release: no published
  version has the call) left such a rest for ever too -- nothing read, so nothing wrote. The write pass now watches
  writability for what it leaves queued, on EVERY transport -- it did for a datagram's, above --: the watcher's mask
  alone, so readability stays what it was (none under a suspension), and the drain goes back to readability alone,
  with its one `eos`. Not for an object that is ending: `disconnect()` stays an abort, what its one write did not take
  is dropped as before. Nothing in qb, the qbm modules or the examples builds an answer that way; an application's own
  raw build does. A write that drains in one call reaches none of it, counted (callgrind, the eight loop passes of
  one request to a TCP session): 4779 instructions through `*this << x` and 4627 through the raw `out()` with g++ 14
  -O3, three fewer than before, 5093 and 4917 with clang 19, the same as before. A pass that leaves output queued
  with writability watched -- every pass a readiness asked for -- pays one test: an answer of 4096 octets through
  `*this << x` written 1024 a pass, three such passes, executes 7501 instructions with g++ 14 (3 more than before) and
  8007 with clang 19 (9 more). The pass that finds nothing watched pays the watch, once an answer: the same answer as
  a raw build executes 7480 (7963 with clang 19) -- before, its rest never left. Fifteen cases in a new binary,
  `raw-output-drains` (over TCP, and over TLS as pins; through the
  library's `write()` and through a session whose `write()` hands its socket a bounded part of the queue a call,
  which makes the partial send on every system -- a Windows loopback socket takes a send of any size whole: a case
  through the library's `write()` that met no partial send says that it proved less, a line on stdout and a
  `partial_send` property -- and which it met: a write that took all of the answer, or none of it); a mutant of the
  watch is caught by six of them.

- **`*this << j` -- a `qb::json` published with `operator<<` on an async io object -- compiles on MSVC (Huly
  QB-1284).** pipe.h's free `operator<<(stream &, const pipe<char> &)` took its pipe as a NON-deduced parameter: a
  candidate for every argument the compiler held convertible to a pipe. MSVC 19.51 holds `qb::json` convertible to
  one: nlohmann's `from_json` for an array type names `pipe<char>::value_type` in its trailing return type, a type
  only the pipe's PRIVATE base `std::allocator<char>` declares, and MSVC does not check that access there (it does in
  a class template's partial specialization) -- so it finds a `from_json` for a pipe, and with it the json's
  conversion. So `object << j` on an `async::output<>` / `async::io<>` / `async::buffered_io<>` object -- over every
  transport -- was ambiguous there between that operator and the object's own `operator<<` (error C2666); g++, clang
  and clang-cl check the access, refuse the conversion and compiled it. The pipe is now a DEDUCED parameter
  constrained to `pipe<char>`, which no conversion reaches; every call with a pipe argument reads as before. A case of
  the json session suite publishes `*this << j` over TCP (an `async::io<>`), and the datagram suite's json cases
  publish `object << j` on `async::output<>` and `async::io<>` objects: MSVC's build of either failed with the old
  operator (C2666), and both build and pass on MSVC and clang-cl now. Since the exclusion below no async object reaches
  the operator, and the deduced parameter has a witness of its own: a json-pipe case streams a `qb::json` into a class
  whose `operator<<` is its base's member, which MSVC reads as ambiguous with the parameter non-deduced (C2666; g++,
  clang and clang-cl compile either). And the operator never takes an async io object
  (one whose type declares `base_io_t`, which every async base does): the object's own `operator<<` publishes a pipe
  operand -- on a stream, the same octets. Chosen for a CONST pipe that came first (it bound the object as it is, the
  member through a derived-to-base conversion), it published the pipe as an expression of its own -- under 3.4's
  datagram rule a datagram of its own: `object << body << "-end"` would have been two --; a non-const pipe or a pipe
  rvalue first was ambiguous between the two on every compiler, and compiles now. A datagram's builder takes a const
  pipe by a non-template `operator<<`, which the free operator -- its stream deduced as the builder, as good a
  template as the builder's own -- cannot make ambiguous (g++ 14 read such a call so).

- **`QB_ENABLE_NATIVE_ARCH` and `QB_ENABLE_LTO`: a switch whose check fails is said as a check that failed, never
  as a switch the compiler lacks (Huly QB-1284).** `cmake/qbCompiler.cmake` asks the compiler about `-march=native`,
  `-mcpu=native` and `-flto` before it adds one, and `check_cxx_compiler_flag` answers no where its try-compile
  fails, or prints a line one of CMake's patterns matches -- the switch's line, or one of a flag the user put in the
  tree's flags. Under
  `-DCMAKE_CXX_FLAGS=-falign-jumps=64` with clang (the performance protocol's flag), or `-Wstrict-prototypes` with
  g++, the three checks failed, the build was configured without what the option asked for, and the one line that
  said why blamed the compiler: "neither -march=native nor -mcpu=native is supported", "LTO requested but not
  supported by compiler". The warning now says what is known -- the check FAILED, asked at this configure or read
  from the cache --, names the log of the try-compile and the way through once that log is read
  (`-DQB_HAS_MARCH_NATIVE=ON`, `-DQB_HAS_MCPU_NATIVE=ON`, `-DQB_HAS_LTO_FLAG=ON` configure without asking; `-U<the
  entry>` or `cmake --fresh` asks again -- and where a toolchain file, a file CMake includes around `project()` (among
  them, each measured: `CMAKE_PROJECT_INCLUDE`, `CMAKE_PROJECT_INCLUDE_BEFORE`, `CMAKE_PROJECT_<NAME>_INCLUDE` and its
  `_BEFORE`, `CMAKE_PROJECT_TOP_LEVEL_INCLUDES`, which CMake reads from 3.24 on, and the
  `CMAKE_USER_MAKE_RULES_OVERRIDE` file and its `_<LANG>` twin, which `project()` includes as it enables a language)
  or a project that
  includes qb sets the entry itself, a normal variable that hides the cache entry or a `FORCE`d one, it says so, and
  that the way is where it is set), and says one thing more where it is so: the same check of NO switch at all,
  asked at that configure, fails too
  -- the case of a user's flag, where no check says anything of its switch. ONE function gives those words to these
  three checks and to the dialect witnesses' two (`qb_failed_flag_check()`, `cmake/qbConfig.cmake`). The checks
  themselves are unchanged -- asked with `CMAKE_CXX_FLAGS` and the flags of the configuration
  `CMAKE_TRY_COMPILE_CONFIGURATION` names (none where it names none under Unix Makefiles or Ninja, Debug's under
  Xcode and Ninja Multi-Config, measured; Visual Studio was not), and linked unless a toolchain file sets
  `CMAKE_TRY_COMPILE_TARGET_TYPE` to `STATIC_LIBRARY` --; the log the warning names is the one the CMake that asked
  writes (`CMakeConfigureLog.yaml` from 3.26 on, `CMakeError.log` before -- measured with CMake 4.5.1 and 3.22.1,
  which is below qb's floor: 3.24 and 3.25 were not run here, the superproject's cmake-floor lane runs them --; a
  failed check records that version in the cache, and both are named, each with its line, where no record is: a tree
  configured by a qb that kept none), never a file found in the tree, which an upgraded tree keeps; and each
  was weighed against the probe the dialect witnesses use (the switch alone, compiled and not linked): with `-arch
  x86_64` in `CMAKE_CXX_FLAGS` on an arm64 Mac the compiler refuses `-march=native` ("unknown target CPU") and that
  probe answers yes, for a build whose every unit would fail; and on a toolchain whose linker reads no LTO object the
  linked check answers no and that probe yes, for a build whose every link would fail. It stays a warning: the
  options are optimizations the build is correct without. With nothing foreign in the flags both are granted as
  before, on Apple clang 21 and g++ 16.

- **A handler that throws no longer terminates the process: the connection it belongs to ends, with
  `disconnect_reason::handler_error`, and an object that serves many peers drops what the throw concerned and goes on
  (Huly QB-1283).** `IProtocol::onMessage()`, `AProtocol::onMessage()` and the shipped protocols' overrides were
  `noexcept` and each called its io's `on(message)` under it, inside a read loop that was `noexcept` too
  (`process_messages()` of `async::input` and `async::io`, `buffered_io::process_input()`); the write pass and three TLS
  steps called `on(pending_write)` and `on(eos)` under `noexcept` frames, and `with_timeout::on()` called
  `on(event::timer&)` under its own: a handler that threw -- on a malformed request a peer sent, say -- called
  `std::terminate()`, every connection of the process with it. The listener's own containment, which its comment said
  covered "a protocol handler", was never reached; and outside those frames a notification handler that threw unwound
  to the listener, skipping what the io's frame does after it (the input a TLS transport holds fed again: the session
  could wait for a readiness that never came), and a QUIC endpoint's event handlers, its creation hook and a stream
  session's `on(eos)` unwound through the backend's event batch, losing every event after it. Now the frame that calls
  a handler contains what it throws, logs it at WARN with its `what()`, and:
  - **a connection ends** -- a stream session, a standalone stream client, a QUIC stream session -- when `on(message)`
    (through any protocol whose `onMessage()` is not itself `noexcept`), `on(pending_read)`, `on(eof)`,
    `on(pending_write)`, `on(eos)` or its own `with_timeout`'s `on(event::timer&)` throws: exactly as if the handler had
    called `disconnect()` with the new reason `disconnect_reason::handler_error` (`-4`) where it threw -- unless it had
    ended the connection itself before it threw: that end and its reason stand, as for every object. No further message
    is dispatched and nothing more is published; the frame finishes its steps -- its write pass sends what the socket
    takes of the output queued and the rest is dropped, and a notification it owes (`on(pending_read)` for the input
    left) may still be called --; the next dispatch disposes of it and `on(event::disconnected&&)` reads the reason.
    Ended, not served on: the handler stopped part-way, what it left of the connection is unknown, and a peer that can
    make it throw would make it throw on every message -- asyncio, Twisted and Go's `net/http` close a connection whose
    data handler raised or panicked. A session whose inactivity handler threw kept no inactivity bound at all: the timer
    is not re-armed by a fire. A QUIC stream session that has ended -- a handler that threw, a `disconnect()`, its write
    bound -- is disposed of at its next hand-over (the `stream_data` dispatch it ended in, a flush, a finish): what it
    still had queued is dropped and its stream reset with code 1, never finished, and it is not told `on(event::eos)`;
    with output queued it stayed registered, its stream open, never told it had ended. Its read bound ends it at once,
    disposed of before its stream is reset (it was reset and told nothing). One disposed of
    (`buffered_io::is_disposed()`, new) is never handed over again, and `publish()` refuses it as it refuses any ended
    io. A session its own protocol ends -- `close_after_deliver()`, a framing error (`protocol_error`) -- delivers what
    it published, is told `on(event::eos)` and has its stream finished (FIN) when the stream has a half of ours to
    finish (a unidirectional stream the peer opened has none), never reset, with or without output left:
    `close_after_deliver()` never finished a QUIC stream, and with `disconnect()` an abort it is the one way to end one
    gracefully. An `on(event::eos)` that throws there ends it with `handler_error` and its stream is reset, as a throw
    in `on(eos)` aborts a TCP connection; a session that finishes itself from its own `on(event::eos)` is not told it
    again (it recursed without end). The stream of a session that ended is remembered with how it ended
    (`is_ended_stream()`), as is one whose data an admission refused (the cap, a creation hook: reset once) or whose
    open `open_*_stream_session()` refused: what the backend still delivers for it is dropped -- never fed to a new
    session, never reset twice, the endpoint's `on(stream_data)` not told -- where a server-associated session,
    forgotten at its end, was replaced mid-stream by the next event of the batch; and the data a session ended on is not
    handed to that hook either, whether it had published first or not. Every byte dropped is GIVEN BACK to the peer's
    credit, as are the input a session still held when it ended or when the transport closed its stream, and the data an
    admission refused: received and never given back, each one shrank the connection's window for good (ngtcp2 gives
    back only what it never delivered). A stream whose session's protocol finished it, on which the peer still sends, is
    stopped at that first dropped data (`STOP_SENDING`, code 0), once: the peer blocked on a window that never moved,
    its FIN never came, the stream never closed, and a few such streams stalled the connection. The memory goes when our
    side no longer reads the stream -- its reset, its stop -- or it fully closes; a half close the peer's half outlives
    (`STOP_SENDING` of a finished stream) stops our read first. A finished stream whose peer never sends again nor
    finishes its half is remembered -- with its session when that one has no server (one with a server hands itself back
    at its end), which the session cap counts -- until it closes or its connection ends, as a stream the peer keeps open
    is: the idle timeout and `max_streams_bidi` bound such a peer. Which half of a stream is ours is the endpoint's role
    (`endpoint::server_role()`, new, protected), not the facade's: a `connector` may listen. `open_*_stream_session()`
    resets the stream it opened when no session is registered for it (the cap, a hook that removed it or threw), which
    stayed open, its id lost; `flush_stream_session()` says whether the session goes on -- false too for one a close its
    own send delivered forgot, where it said "goes on" and the caller's reference dangled -- and
    `finish_stream_session()` whether a FIN was sent, one whoever sends it (a finish the session's `on(event::eos)` made
    of itself sent one, and the finish around it a second), none on a stream that closed under it (they said whether a
    session was found); each keeps the session alive across its hand-over (a close its send delivered freed it under the
    call). A session of qb's own stream-session base (`quic::stream_session`, `quic::client`) now carries what only the
    registry knew of its stream: that it is gone -- it closed whole, its connection's sessions were cleared, or, taken
    out of the registry, the registry admitted another session for it -- and that its FIN went out. A close of one half
    -- the peer's reset of its own, a stop of our read -- leaves our sending half to whoever still holds the session,
    which may answer, finish or reset it (review 7: told gone there too, it could do neither, and the stream never
    closed). The backend says which close is of one half (`backend_event::one_half`, `event::stream_closed::one_half`,
    new): its reason cannot -- ngtcp2's close of a stream after any reset or stop reports `reset` too (review 8) --, and
    a backend that does not say it has every close read as whole, as before; a stream with one half of ours closes
    whole. The registry keeps, weakly, every session it lets go while that half is ours -- one the application takes out
    (`unregisterSession()`), one past such a close, whoever else holds it (review 9: qb's own frames counted as its
    holders, and one taken out from elsewhere died untold); `taken_out_count()`, new, counts them -- and tells it when
    the stream closes whole; data for such a stream admits no second session: dropped, given back, and the peer's half
    stopped at its first such data, as a finished stream's. A session held past its registry's entry is treated by its
    stream: one whose stream is gone is neither reset nor finished, sends nothing more and takes nothing more
    (`publish()` and `operator<<` refuse it, as they refuse a session closed by `close()`), and leaves no mark -- it was
    reset, its close told twice, its output sent into the closed stream; one whose stream goes on is remembered as ended
    when it ends, its unread input given back -- it was not, nor given back, and what the batch still held for its
    stream admitted a new session mid-stream --, and a flush or a finish reads it as going on, whoever unregistered it,
    a handler under its own send included. One that leaves its stream unended -- dropped by its holder, or disposed of
    outside its end (a direct `dispose()`, which forgot it: review 9) -- is settled after the endpoint's next drain of
    its events -- a read, the timer, a call that sends, credits, resets or stops --, its destruction counted (its own
    stream's next event may never come: review 9; nor another stream's, and settled inside a flush or a finish, before
    the session was kept alive, it could free that session under the call: review 10). qb's facades settle in
    `endpoint::drained()` (protected, new), which the endpoint calls after each drain's reap, outside its guard --
    `final` there: a derived class cannot replace the settlement (review 11), its own work after a drain, sends
    included, goes in the facades' `settled()` (protected, new), called after it (review 12: `after_dispatch_events()`
    may not send, and runs before it) --; a facade of one's own calls `io_handler::settle_taken_out_streams()`
    (protected, new) after its own. The settlement is one call of the endpoint -- what a handler under its resets throws
    goes on from it (review 11) --, allocates nothing, and a reset or a credit that fails there is logged, the others
    settled. An operation that began on a connection acts on nothing of it once its transport ended under it -- a
    creation hook's send, a handler's, a disposed session's `on(disconnected)` failed the UDP write, and a connect()
    from the close's handler made connection 0 another one --: no mark, reset, stop, FIN, send or credit, and the facade
    tells the application nothing of the old connection's event (`endpoint::transport_epoch()`, new; review 11: its
    credits; review 12: the admission's mark and reset -- the new connection's stream of that id reset, and dropped --,
    a refused open, a registration's credit, the hand-over, a refused send's settlement; review 13: the data whose
    hand-over ended it, a stream close whose handling ended it). A session that ends under its read whose stream is no
    longer its own -- closed whole, its connection's sessions cleared, another session registered for it -- is disposed
    of there whatever it queued, its stream not reset (review 12: one with output queued was never told its end, and the
    endpoint was told the data it ended on). What a stream owed -- what came, what its session held, what the read
    consumed -- is given back after the stream's reset or stop, never before, and all the same when the reset or the
    stop throws (review 12). A session the registry refuses -- its creation hook threw -- is told its stream is not its
    own before its disposal, which hands a server-associated one back to its server: read as disposed of outside its
    end, it was settled too, and the refused stream reset a second time, or at its first data after a refusal at
    stream_started (review 10). The stream is remembered as ended and reset -- finished, never reset, when its FIN left
    (review 9: a RESET_STREAM followed the FIN) --, and what its input held when it was last seen is given back, after
    the stream's reset or stop as what the data carried (review 11) -- it was lost to the connection's window, and the
    data admitted a second session mid-stream (review 8). Another session's registration gives back what the one taken
    out owed once the new one is registered (its entry, kept for its end, was overwritten when the new one was taken out
    in turn; given back before it, outside a dispatch the credit's events found no session to forget: review 9). One FIN
    per stream, whoever sends it: it is counted before it is sent -- a handler under that send that finished the same
    session sent a second --, a second finish sends none and says false, and nothing the session writes after it leaves:
    `publish()` and `operator<<` refuse it, and what reaches its output past them is dropped at its hand-over -- it was
    sent after the FIN (the native backend dropped it: ngtcp2 answers STREAM_SHUT_WR). A send the backend refuses -- it
    throws: a chunk, a FIN -- ends the session (`buffer_overflow`), disposed of and its stream reset there (review 9: no
    later hand-over was scheduled): going on, the stream had a hole where the chunk was, or a FIN the backend may have
    taken was sent again (reviews 7 and 8). A send throws when the backend refused the data; what fails after the
    backend took them -- the packets' drain, an allocation, a handler under that drain -- is held by the endpoint and
    goes on from its outermost call: from the send itself when it is that call, and a layer that must tell the two apart
    opens a `call_scope` around its sends, as qbm-http's HTTP/3 connection does (review 9: a FIN that had left was
    followed by a reset; review 14: "throws only when refused" said too much). The native backend counts a chunk once it
    is queued -- an allocation that fails queuing it takes nothing, where its bytes and offset were counted for ever --,
    and what its own drain throws after the data was taken is logged and leaves the attempt due: the next drain writes
    it, and a failure that persists comes back from that drain (review 10: held and rethrown at the top of the next
    drain, it cost that drain every packet and event, and a server's loop over its connections). A DATAGRAM goes the
    same way: the native backend counts it once queued and logs what its drain throws once it took it, and the
    endpoint's `send_datagram()` holds what fails after the take (review 13, found by the DATAGRAM half of the
    allocation sweep: a DATAGRAM whose send threw had gone out). What ngtcp2 took in a write is recorded before its
    packet is built -- an allocation that fails building it loses that packet, which ngtcp2's loss recovery sends again
    (review 12, found by the allocation sweep of a native send: built first, the bytes ngtcp2 had taken were still
    queued and written again, the stream's data twice). A session whose handler registers another session for its stream
    is not reset with it when it ends, and one that ended is disposed of there, whatever it queued (review 10: with
    output queued it was handed over nowhere, never told its end). A stream remembered as finished by the read that
    found its session left it unended is stopped at that data, as at the data after it (review 10: the peer's half was
    stopped one data late). A session type of one's own, which carries none of that, goes by the registry, as before;
    its one FIN is the finishes on the stack's to keep, a finish under the FIN's send of another included.
    `admit_stream_data()` and `forget_stream()` are each one call of the endpoint -- a facade of one's own may call them
    outside a dispatch: a handler's exception then left between a send and the release of its bytes --, and the reads a
    facade nests (a handler of one session that feeds another) are each given back once: the outer one's input was given
    back at its stream's close and again by its read. A read's frame leaves the stack on every way out -- a `process()`
    of a type of one's own that throws included: it was left there, dead, and read by the next close.
    `io_handler::drain_stream_output()` (protected, for a facade of one's own) returns what it left of the session
    (`stream_end`, `[[nodiscard]]`; it returned nothing), and a facade of one's own calls `admit_stream_data()`, as the
    shipped ones do: `feed_stream_data()` alone cannot tell a stream to reset from one already reset or finished. One
    that ends outside a dispatch -- its own timer, a `disconnect()` made elsewhere -- still waits for that hand-over, as
    before: a QUIC stream session has no watcher of its own. A stream the transport closes forgets its session without
    `on(event::disconnected)`, which is for an end the session or qb-io made: the endpoint's `on(stream_closed)` reports
    that one.
  - **an object that serves many peers, or reads one stream others write, goes on**: a datagram object (`udp::server`,
    one socket for every peer) drops the rest of THAT datagram with its protocol's state, where ended it would have been
    deaf to every peer after one datagram; a `file_watcher` skips the message (consumed, its protocol reset to the next
    one's start) and reads on, and its raw `on(event::file&)` no longer skips the read of the change it came with; an
    acceptor's message is ONE connection: the accept protocol contains its handler's exception and goes on listening,
    and a timer of its own that throws -- an acceptor's, a datagram object's -- leaves it listening, its timer armed
    again with its timeout when the handler had neither re-armed it nor ended the object (a periodic sweep stopped for
    good after one throw). Which objects serve every peer is declared by their transport: `transport::udp`'s
    `has_reset_on_pending_read`, and `accepts_connections` (new) on `transport::accept` and `transport::saccept`. A QUIC
    endpoint goes on: every dispatch it makes -- an event to its handlers, the close a failed transport delivers, the
    credit drain, the reap (`after_dispatch_events()`), the backend's own `drain_events()` -- HOLDS what it throws, so
    that every event of the batch is drained -- and delivered, but what a failed transport's close leaves after it
    (review 9) -- and the reap runs, and the first exception goes on once the endpoint's OUTERMOST call has done its own
    work (`endpoint::call_scope`, new and public: a layer with work of its own after its calls of the endpoint opens one
    too, as qbm-http's HTTP/3 connection does around the write offset it reports to nghttp3); a later one is logged with
    what threw it. A call of the program -- a send, a reset, a credit, a `poll()`, an open, a registration, a flush or a
    finish of a stream session -- hears it, as qbm-http's HTTP/3 client reads it under a submission it makes (cut
    short); a call made under a handler never does; under the loop the listener contains it. Thrown on at once, it left
    from the middle of the endpoint's own work: a `close()` half done (`is_open()` true, the socket bound, no `listen()`
    or `connect()` possible after it), the events queued behind a failed transport's close never delivered, a hand-over
    between a send and the release of the bytes it sent, which went out twice. `close()` always ends before anything
    goes on, and the destructor logs what its close held. An actor that calls an endpoint hears there what an unrelated
    handler threw, and qb-core's fail-stop stops its core unless the call catches it. An `on(StreamSession&)` that
    throws ends that new session -- with the reason the hook ended it with, if it had -- and refuses that admission, as
    a hook that removes the session does (on the data path its stream is reset with code 1).
  - a server's `on(Session&)` hook that throws ends that session -- registered and started -- with `handler_error`, or
    with the reason the hook ended it with before it threw, both read and set on its io base
    (`disconnection_reason()`, `disconnect(int)`), never on what the session declares, and `registerSession()`
    returns `nullptr`, as when the cap refuses: the caller goes on -- an acceptor, or an actor that hands sockets over,
    which a rethrow reached and whose whole core qb-core's fail-stop then stopped.
  - **any other handler the listener calls is a leaf** -- a timer of an object of one's own that is not an io, a
    signal, a directory watcher's change: the listener contains it, now logging its `what()`, and the loop goes on; so
    does the loop for a `defer()`ed callable and for a `callback()` or `scoped_callback()` on its timer, whose
    exceptions were contained without a word (review 27: a deferred start that failed left its object closed in
    silence) -- run inline, a `callback()` lets its exception reach its caller, as a direct call does, and a
    `scoped_callback()` contains and logs it, its caller going on. Also said now, each where it is contained: a
    `make_pipeline` transform or send that threw -- a `channel_closed` the transform throws itself included -- (the
    pipeline ends), a saga's compensation that threw (the rollback goes on), a QUIC stream's settlement that failed
    after its refused send and the credit given back after an end that failed (the first failure goes on), a QUIC
    backend's deadline a drain could not read (its timer armed to read it again, where it was left as it was: an idle
    connection served no PTO and no idle timeout until traffic came). Each is one WARN line, with `QB_WITH_LOGGING`
    (the default; on stdout with `QB_STDOUT_LOGGING` instead; with neither, nothing is written), and a log line never
    throws (below). A pipeline that ends otherwise
    than by `in` closing -- that failure, or its consumer closing `out`, which the worker meets at its next send, the
    value it then holds dropped -- now closes `in` too: its producers are refused there (`send()` throws
    `channel_closed`, `try_send()` and `send_for()` return false) where they parked for ever once `in` filled (review
    28), so a producer that feeds a pipeline whose consumer may stop catches `channel_closed`. `noexcept` is dropped
    from `onMessage()` (an override that keeps it still compiles, and still terminates) and from `with_timeout::on()`.
  - the JSON protocols (`json`, `json_packed`) keep their own `try` to the parse alone: a handler's exception there was
    taken for a malformed message -- `not_ok()`, a protocol error, nothing logged.
  - a connection an acceptor's handler did NOT take -- it threw first, or it returned without moving the socket -- is
    closed: the read loop's `flush()` after it only forgot the accepted descriptor, which leaked, open and its peer
    never told, for the life of the process.
  - 314 cases pin it: 313 new, 297 in qb and 16 in qbm-http, and one that was there already. The 55 that pin the first
    change -- 54 new and the one already there -- fail on the base: 29 end the process (`std::terminate()`), 26 fail an
    assertion. 194 came with later rounds of the change, after its reviews, and fail on the round before them (26 on the
    fourth round's code, 10 on the fifth's, 14 on the sixth's, 10 on the seventh's, 14 on the ninth's, 14 on the
    tenth's, 7 on the eleventh's, 18 on the twelfth's, 15 on the thirteenth's, 8 on the fourteenth's, 5 on the
    fifteenth's, 7 on the sixteenth's, 3 on the seventeenth's, 4 on the eighteenth's, 5 on the nineteenth's, 11 on the
    twentieth's, 5 on the twenty-first's, 6 on the twenty-second's and 12 on the twenty-third's -- two of them a use
    after free, each under AddressSanitizer, the tenth's in a Release build too: an end-of-stream told to a destroyed
    session; one the native backend's stream data given twice, one its DATAGRAM gone out from a send that threw); the 48
    that pin what an earlier round already did each fail under a mutant of the lot's code -- three of them with a
    session type of one's own, whose registry rule no other case runs --, and so does one control, which holds the
    change's own guard from reaching too far: a response whose FIN went is not reset when its peer resets its half
    afterwards. So do the 16 of the ninth round, which use what it added (`taken_out_count()`, a close's `one_half`), so
    that no build of the round before holds them: each fails under the mutant that undoes what it pins. Of 148 mutants,
    each planted alone and the binaries rebuilt, 141 are caught, 5 do not compile, and 2 survive that no test can tell
    from the code: the `call_scope` of `listen()` taken out -- a server's flush never fails its transport -- and that of
    `connect()` -- it drains no event, and the failed transport's own scope lets the exception go on the same way. The
    qbm modules' protocols keep their `noexcept` `onMessage()`: their server-side handlers are contained by the modules
    themselves.

- **A log statement never throws, and never waits for memory (Huly QB-1283, review 29).** The vendored logger (nanolog,
  `qb/src/qb/vendor/nanolog/`) builds a record in place and queues it without a throw: only the evaluation of a field's
  own expression -- the caller's code -- can still throw out of the statement. A field the record cannot hold (memory
  exhausted) or format (its `operator<<` threw, or left its stream failed -- the stream's own verdict: an exception its
  inserter caught, or a value it could not insert, a streambuf with nothing to insert included) cuts the line there, and
  the line ends with ` [cut: memory exhausted]` or ` [cut: a field could not be formatted]`: it threw `std::bad_alloc`,
  or the field's exception, out of the statement -- from a `noexcept` frame, the end of the process --, or recorded a
  failed field cut short and went on. A line the queue cannot take is dropped and counted, and the next line that can
  allocate the queue's next 8 MiB buffer writes the count as one of that buffer's first lines, at CRIT -- a count line
  that cannot be queued in its turn puts its count back --: that allocation's `std::bad_alloc` left the queue full for
  good, and every later log statement, on any thread, spun for ever -- a core thread inside its log line, and
  `Main::join()` never returned. The buffer's records are allocated through `operator new`, whose failure throws (its
  `std::malloc` was never checked: the first record was written through the null pointer), and the queue's list of
  buffers allocates nothing (a `std::queue` node could fail after the buffer had not). The reset of the index a writer
  claims its slot with is released, and the claim acquires it: relaxed, it let a writer that claimed a slot after the
  rotation read the buffer the rotation had replaced -- by the C++ memory model, on a weakly-ordered processor; no run
  has shown it. A roll of the log file whose next stream cannot be allocated writes on into the current file and is
  tried again at the next line: it closed the current file first, and the `std::bad_alloc` ended the program from the
  writer thread. The `QB_STDOUT_LOGGING` fallback puts each statement in a `try`: nothing thrown inside it leaves it --
  a field's own exception included, where with nanolog that one is the caller's -- and marks every cut a throw makes
  there as the line writers do (`qb::io::cout()`, below). So a log line whose fields cannot throw -- literals, numbers,
  `what()`, qb's own objects -- is safe in a `noexcept` frame. Eight cases pin it, the allocation failures made through
  nanolog's test-only hook: four in `qb-io-test-unit-guaranteed-logger-buffer` (a rotation that cannot allocate, alone
  and under four producers; a count line that cannot be queued; a roll that cannot), three in
  `qb-io-test-unit-nanolog-record` (a text and a scalar the record cannot hold, a field whose `operator<<` throws or
  fails its stream), and the fallback's in `qb-io-test-unit-stdout-log-fallback`.

- **The logger prints a line's timestamp itself, without `strftime()` (Huly QB-1283).** nanolog's writer thread
  formatted the UTC breakdown of each line's time with `strftime("%Y-%m-%d %T.")`, and `strftime()` is the C library's
  door to the time zone: on macOS the writer thread's first call opened `/etc/localtime` and
  `/var/db/timezone/zoneinfo/posixrules` and closed them (an `open()` interposer in qb's macOS CI saw both, once a
  process, and none once nanolog printed the fields itself; Apple's `strftime()` calls `tzset()`) -- at the process's
  first log line, for a timestamp that is UTC and needs none of it. Every line paid the call; and a program that counts
  its descriptors saw them for an instant, on a thread that was not its own: qb's close-after-peer fixtures read one as
  a descriptor their case had left open, the first case of a process that logged -- three reds of the macOS CI, none of
  them a leak. The fields of qb's own breakdown (`qb::safe_gmtime`, integer arithmetic) are now printed directly: the
  same bytes for every instant of the years 1970 to 9999, where the C libraries compared write the same --
  `qb-io-test-unit-nanolog-record` sweeps them against `strftime()` (more than 370 000 instants: every second of two
  days, every day to 2105, the whole range to the end of 9999) --, and outside those years the text that test pins as
  written. A clock before 1970 prints its date: the count of microseconds is signed, and it was read as unsigned -- one
  microsecond before the epoch printed the year 586524, and on Windows the C library's `strftime()`, which takes no year
  past 9999, ended the process on it. A year past 9999 is written with all its digits. nanolog.cpp is compiled there
  with seventy-one names undeclared -- the C library's formatters (glibc's `wcsftime_l()` among them), its local-time
  and UTC conversions (glibc's and Apple's `timelocal()` among them) and its parsers that convert through local time
  (glibc's `strptime()` and `strptime_l()`, `getdate()` and `getdate_r()`), Apple's `tzsetwall()`, `time2posix()` and
  `posix2time()`, the Microsoft CRT's own (its 32- and 64-bit localtime, mktime, ctime and `_wctime`, `_tzset`,
  `_strftime_l`, `_wcsftime_l`, `ctime_s`), the C++ library's (`std::chrono`'s time zones: `current_zone()`,
  `locate_zone()`, `get_tzdb()`, `get_tzdb_list()`, `reload_tzdb()`, `remote_version()`, `zoned_time` and its alias
  `zoned_seconds`, `zoned_traits`, whose `default_zone()` calls `locate_zone()` inline; its clocks that count leap
  seconds, `utc_clock`, `tai_clock` and `gps_clock` with their time-point names, `clock_cast()` and
  `get_leap_second_info()` -- libstdc++ reads the time-zone database for them once the leap table built into it has
  expired, Microsoft's library on their first use --; `file_clock`, whose `to_utc()` reaches Microsoft's through
  `utc_clock`; `std::time_put`, `std::put_time`) and qb's three that call one
  (`qb::safe_localtime()`, `qb::format_utc()`, `qb::to_iso8601()`): a call of any is refused and, but for `gmtime` (a
  variable of nanolog.cpp's own), its address --: it names none. The list holds the names nanolog.cpp would write, not
  what they call: a function of another translation unit, or a body in a header read before the fence, that reaches
  the time zone under a name the list does not hold is not seen. The fixtures'
  census no longer takes another thread's descriptor for the case's: each moment is one scan of the process's
  descriptors, each descriptor is looked at when first seen -- which file it names (its device, inode and type, and on
  Linux the kind of an anonymous inode: an epoll set, an eventfd and a timerfd share one), what to call it --, and one
  more at a case's end is looked at again for a quarter of a second before it is called left open: one that closed
  meanwhile is said in a line and fails nothing, one that stays fails, named -- a socket by its type, whether it
  listens, its two ends and why it has no peer, anything else by its type, its mode and its path. A descriptor closed
  under a case fails it too, named, when it was the process's own -- one that every census of the process saw since its
  first, whose start settles for a quarter of a second so that another thread's is not taken for it: a close of a wrong
  number, of the loop's own descriptor (one descriptor fewer at a case's end had failed until the census told another
  thread's apart; another thread's, caught open by a later start, is still a line). One of the process's own gone
  between two censuses -- closed by a plain test, a destructor after a case's end, a case that failed first -- is said
  in a line too. The lines that fail nothing are a passing test's output, which no job log shows: qb's CI counts them
  after each run of the suite, from CTest's own log (`scripts/ci-descriptor-census-notes.sh`; a run with no such log is
  a warning of the job). The same census ends the cases of `close-after-peer-posix` and `session-close-after-peer`,
  which compared two counts; four cases of the first hold the census itself, and a fifth on Linux.

- **On Windows 11, a process no one sees gets the 1 ms timer resolution qb-io asks for (Huly QB-1283).** qb-io's static
  initialisation asks for it (`timeBeginPeriod(1)`, since 2.6.0), and Windows 11 does not guarantee a process that is
  fully occluded, minimized or otherwise invisible a resolution finer than the system's default, 15.625 ms, unless the
  process opts out of that power throttling: a process with no window or one no one sees -- a headless server, a CI
  job, a console process left behind another window -- had its request ignored about 3 s into its life, and every wait
  shorter than a tick lasted one from there. Measured on Windows 11 Enterprise LTSC 2024 (10.0.26100) in a process with
  no window and in one whose console window is never shown: from about 3 s on, `Sleep(1)` 15.9 ms and a 1 ms timer of
  the loop 16.0 ms, where they took 1.9 and 2.1 ms in its first moments (a Windows service, in session 0, was not
  measured). Found as three
  `qb-core-test-system-spawn-on` cases, whose sink sleeps 150 µs per event, ending under the engine's watchdog in every
  preset of the Windows gate (64 to 69 s each, where the gate before had passed the same binary whole in 41 s; 8.7 to
  11.8 s each with the opt-out). qb-io now also takes the process out of the throttling of its timer resolution: it
  reads the process's power-throttling state (`GetProcessInformation(ProcessPowerThrottling)`), sets
  `PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION` in its control mask, clears it in its state mask and writes the
  state back (`SetProcessInformation`): the request is honoured. A write replaces the whole state, so where the system
  answers the read (Windows 11 22H2 and later) the rest stays as the process had it: the execution-speed throttling
  (EcoQoS: a background process run slower) left to the system, or set by a launcher before the process ran (measured:
  kept); and a control mask that holds the bit already is a choice made explicitly -- a launcher's, its timer requests
  ignored on purpose (the bit in both masks) -- and is kept: nothing is written (measured: control and state 0x4 kept),
  the request then ignored as that launcher chose. Where the system does not answer the read (Windows 11 before 22H2),
  the bit is written alone and a launcher's choice -- its EcoQoS included -- is dropped. A process does not start with
  the power-throttling state of the process that created it (measured on 10.0.26100: the children of a process that
  opted out read control 0 and state 0, suspended at their creation and once running), so a qb process's children are
  throttled as any process unless they opt out themselves. What it costs: the process holds the 1 ms resolution for its
  whole life, seen or not -- what Windows 11 meant to save; `timeBeginPeriod`'s documentation says a higher resolution
  makes the scheduler switch tasks more often and can keep the processor's power management out of its power-saving
  modes. A program that sets its own power throttling after qb-io's initialisation must carry the bit in its control
  mask: Microsoft's documented EcoQoS / HighQoS call (`ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED` alone)
  replaces qb-io's opt-out (measured: the state then reads without the bit) and hands the timer back to the system,
  which may throttle it to the tick again. One call gives the resolution back on purpose:
  `PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION` in both masks (measured: `Sleep(1)` 15.6 ms at once). Whether
  Windows throttles a process no one sees at all varies: the same machine, at another time, did not. A Windows that does
  not know the bit refuses the call and honoured the request anyway (before Windows 11); both functions are resolved at
  run time and their names spelled in qb-io, so the library loads where they are absent and builds with an SDK that
  lacks them. `qb-io-test-system-timer-resolution` (Windows) holds the process's state where the system answers that
  class, and five children of its own: one with no window and one whose console window is never shown -- past 4 s into
  their life, at most a quarter of the time of their 1 ms `Sleep` calls and 1 ms loop timers spent in batches whose mean
  reaches 4 ms (2.0 ms with the opt-out, 16.0 ms without) --; a control that undoes the opt-out and measures the same,
  by which the test prints `timing half: LIVE` (Windows throttles a process no one sees at that moment: the two verdicts
  test the opt-out) or `timing half: VACUOUS` (it does not, and they test nothing of it -- never a failure); one whose
  EcoQoS was set before it ran, whose state keeps it; and one whose timer requests were set to be ignored before it ran,
  whose state keeps that choice. It prints the state each child had when it was created. Where the system answers the
  class and knows the bit, a launcher's choice that could not be set, or a child whose state is not answered, fails the
  case, never a printed skip; the test process's own state is held to the rule -- the bit in its control mask, and the
  bit in its state mask too said as its launcher's choice, kept, never a failure. A second case feeds those judgements
  states and lines no host gives on demand: the control's `timing half: LIVE`, `VACUOUS` and `NOT KNOWN` held under
  ctest on any Windows host.

- **A pass of the event loop on kqueue reports what is ready, and waits, after a watched descriptor was closed (Huly
  QB-1283).** A watcher stopped before its descriptor is closed leaves the loop the removal of the descriptor's filter
  for its next pass, and that change finds the descriptor gone: no filter on macOS (ENOENT -- XNU drops a descriptor's
  filters at close and looks for no descriptor to remove one), no descriptor on FreeBSD and OpenBSD (EBADF), and no
  filter anywhere once a new descriptor took the number (ENOENT). A `kevent()` call whose changes met an error returns
  that error alone -- XNU, FreeBSD and OpenBSD neither scan for what is ready nor wait then --, so the pass reported
  nothing, not even what was ready on every other descriptor: a non-blocking pass returned empty, a blocking one at
  once, its timer unfired. The kqueue backend makes the call again, with the changes those errors resubmit and the same
  timeout, while it returns errors alone (three times at most); a round that killed a descriptor -- a change the kernel
  refused: a number that is not open, a kind of descriptor kqueue does not watch -- scans the rounds after it without
  waiting, its `EV_ERROR` told in the pass. kqueue is qev's default backend on macOS and NetBSD (FreeBSD and OpenBSD
  when it is chosen); epoll, poll and select were not affected. Found as a `qb-io-test-unit-quic-adapter` case red on
  macOS in two of four runs of qb's cmake lane: a non-blocking pass that should have retried a credit drain on
  `EV_WRITE` invoked nothing. `qb-io-test-system-closed-descriptor-pass` pins it under kqueue, on macOS (a descriptor
  closed beside a writable one; a closed descriptor's number taken again; a blocking pass waiting for its timer), and
  holds the retry itself (in a build without assertions, a killed descriptor told without waiting: a retry that waited
  after a kill went red there) -- on Linux the matrix runs it under epoll and io_uring, which never had this defect --;
  qev's `test-loops` runs the same legs on every backend the build has, kqueue's required wherever kqueue is built in.

- **A blocking pass of the event loop on io_uring waits for its deadline after a watcher was stopped (Huly QB-1283).**
  Stopping a watcher submits an `IORING_OP_POLL_REMOVE`, whose own completion -- and the one of the poll it cancels --
  is posted as soon as it is submitted: the next blocking pass found completions waiting, did not sleep, found nothing
  in them to tell, and ended at once, its timer unfired -- a park that did not park, after every watcher a pass stopped
  -- or changed: a new event mask, a watcher started again. epoll, poll, select and kqueue wait there. A wait that only
  completions changing nothing ended -- a remove's own, a poll of an older generation -- now waits again for the time it
  has left. Found by `qb-io-test-system-closed-descriptor-pass` (its blocking-pass case, red on io_uring alone, 20 of
  20); its ready-descriptor case holds the other half -- a completion that tells something ends the pass at once --, and
  qev's `test-loops` holds both.

- **A blocking pass of the event loop on epoll waits for its deadline after a watcher was stopped on a descriptor that
  stays ready (Huly QB-1283).** epoll removes a stopped watcher's descriptor from the kernel's set lazily -- upstream
  libev's `epoll_modify()` ignores the removal, "on the assumption that the fd is gone anyways" -- and takes it out at
  the event that follows. A descriptor that stays open and ready gave that event at once: the next blocking wait
  returned with it, fed nobody, and the pass ended there, its timer unfired -- a park that did not park, once per such
  stop. qb stops a read watcher on a readable socket by design: a suspended reading (`pause_reading()`), a size guard.
  The same for a descriptor epoll refuses (EPERM, a regular file): the backend's list of them made the pass after the
  stop non-blocking, and that pass took it off and ended. A blocking wait whose events fed nothing now waits again for
  the time left to its deadline, never more than the whole wait (the bound the other backends make a wait again
  against); a non-blocking pass, an interrupted wait, and a loop whose kernel state must be made again end as before,
  and a non-blocking pass costs what it did (the NOWAIT pass over a quiet socket, 98 ns before and after with g++-14,
  101 before and 100 after with clang 19, whose builds now inline the wait too; measured in a shuffled order). epoll
  is qb's default backend on Linux. On Windows, over wepoll, it never arose: the last watcher stopped on a socket
  takes it out of wepoll's set at once (Huly QB-317). `qb-io-test-system-closed-descriptor-pass` holds it (a pipe left
  readable, a regular file; red on epoll alone before; a removal the kernel refuses still ends the pass, after one
  wait), qev's `test-loops` the same legs on every backend, and its `test-wepoll` pins one wait per pass after such a
  stop on Windows, and that the pass ends at its timer, fired (the entry below). linux aio (`QB_EV_USE_LINUXAIO`),
  whose fallback for the descriptors `io_submit` refuses is an embedded epoll set, had the same through that set's own
  poll: fixed there too.

- **Windows: a blocking pass ends at its timer (Huly QB-1283).** The loop's wait on Windows is wepoll's, which took
  `GetQueuedCompletionStatusEx()`'s own time-out for the end of its wait -- and that call can return before its
  time-out (seen up to 9.3 ms early on a 100 ms one): the pass ended with its timer not due and nothing invoked, and
  `run_once_for()` returned 0 before its cap. Its callers that loop (`run_until()`, `run_for()`, a VirtualCore's park)
  went round once more; one that counted passes, or asserted its timer fired after one, saw it. wepoll's wait now goes
  on, after any return that brought no event, until `QueryPerformanceCounter` -- the clock the loop judges its timers
  on -- reaches its deadline, still one wait of the loop's (a wait after which the loop's kernel state is made again
  still ends the pass, as on every platform); a non-blocking pass reads no clock for it, a timed wait
  reads the counter once (about 12 ns, within the spread of a timed pass of about 1 µs). qev's `test-wepoll` asserts
  the timer fired in each pass (400 passes a leg under MSVC and clang-cl, none unfired), and holds it in a build whose
  call returns at half its time-out (every pass unfired before, none after).

- **Windows: `QB_SANITIZE=address` builds with cl in every configuration, and is refused with clang-cl (Huly
  QB-1283).** cl's AddressSanitizer warns C5072 for an object compiled without debug information, an error in
  GoogleTest's own targets, which build with `/WX`: a Release or MinSizeRel build stopped there, nothing linked. Those
  configurations are given `/Z7` under the sanitizer now, and link with `/DEBUG` under it: without a PDB a report
  read `module+offset` for every frame of qb's (a heap write one byte past its block, planted in a test: 24 of its 28
  frames), with it each frame names a function, file and line. `/OPT:REF` and `/OPT:ICF` are given beside it, since
  `/DEBUG` alone turns the linker to `/OPT:NOREF /OPT:NOICF`: the binary keeps the layout of the configuration -- and
  so a frame in a function `/OPT:ICF` folded into an identical one may name that twin, as in any Release binary of
  MSVC's. Built and run clean in all four configurations -- Debug, Release, MinSizeRel and RelWithDebInfo:
  `close-after-peer-alloc` and `reconnect-contract` in each, `uri-alloc` in the three that build it; 0 warnings, 0
  reports. clang-cl takes the same MSVC options, and nothing linked there either -- CMake links its objects without the
  sanitizer's runtime --; with the runtime named by hand its binaries do not run clean: a later thread's `thread_local`
  initializer writes into storage the MSVC C runtime had poisoned at an earlier thread's exit. The configure refuses
  it, with the reason -- and names `QB_DEBUG_MEMORY` when that legacy alias is what asked for the sanitizer.

- **A blocking pass that killed a descriptor tells it without waiting (Huly QB-1283).** A descriptor the backend refuses
  while the loop makes a pass's changes is killed there, its watchers stopped and told `EV_ERROR`: with epoll,
  `epoll_ctl`'s ENOSPC (`fs.epoll.max_user_watches` reached) or ENOMEM on a descriptor that is open, in every build, and
  EBADF, ELOOP or EINVAL in a build without assertions. The pass then slept its whole timeout -- the next timer, or the
  loop's longest wait -- before telling it. The loop cuts the wait of a pass whose changes killed a descriptor (linux
  aio, which makes its changes inside its poll, cuts its own: below); an `EV_ERROR` callback that starts its watcher
  again on a descriptor still refused has it told again at the next pass (below). qev's `test-linux-internals` holds it
  in every build, and `qb-io-test-system-closed-descriptor-pass` in a build without assertions, under epoll -- the case
  runs under whichever backend the run selects (CI: epoll and io_uring on Linux, kqueue on macOS; poll and select by
  hand).

- **A watcher its `EV_ERROR` callback starts again is asked for again (Huly QB-1283).** A descriptor the backend refuses
  is killed: its watchers are stopped and told `EV_ERROR`. One the callback starts again with `ev_io_start` alone -- the
  same descriptor, the same events, no `ev_io_set` -- left the next reify nothing that changed, and the backend that had
  refused it was never asked again: the watcher active and silent for good on Linux epoll, kqueue, event ports, io_uring
  and linux aio (poll and select kept the descriptor in their sets; Windows' epoll removed it with its last watcher).
  The loop now asks the backend again after every kill: a descriptor still refused is killed and told again at the next
  pass, one no longer refused -- epoll's watch limit freed -- is watched. A callback that starts its watcher again at
  every `EV_ERROR` on a descriptor that stays refused is therefore called at every pass, as under poll and select -- the
  watcher's stop is the answer to `EV_ERROR`; qb's own watchers never start again that way. In a build without
  assertions, `qb-io-test-system-closed-descriptor-pass` fails without the fix under epoll, io_uring and kqueue (poll
  and select are its controls), and qev's `test-loops` under each of them and linux aio (event ports by reading: no lane
  runs them); qev's `test-linux-internals` holds it in every build, on epoll (refused again, and watched once the
  refusal ends) and on linux aio's EINVAL fallback (refused again).

- **A blocking pass of the event loop on linux aio waits for its deadline after a watcher was stopped, and tells a
  descriptor its submission killed without waiting (Huly QB-1283).** The backend `QB_EV_USE_LINUXAIO` compiles in (off
  by default) has both defects of its siblings: stopping or changing a watcher cancels its poll, and the cancelled
  poll's event, of an older generation, ended the next blocking wait at once with nothing to tell; and the pass's
  changes are submitted inside its poll, after the wait was sized, so a descriptor refused there -- `io_submit`'s EBADF
  in a build without assertions, or epoll's ENOSPC or ENOMEM in its EINVAL fallback, in every build -- was killed and
  then waited for. The cancelled poll's event is posted by a kernel worker after `io_cancel` returns, so a pass finds it
  in the ring as it begins or is woken by it, as the scheduler has it: either way it tells nothing, and the pass sleeps,
  or sleeps again, for the time it has left; an interrupted wait still ends it; a kill at submission cuts the wait. One
  pass still ends at once with nothing told, as in libev: the one that regrows linux aio's ring (EAGAIN) -- or, when no
  new ring can be had, switches to epoll alone. qev's `test-linux-internals` makes each order -- each in a process of
  its own, and every check whose loop may be an io_uring one on a thread of its own: io_uring's ring teardown queues
  task work on the threads that used the ring, which interrupts the wait in progress when it arrives if the kernel does
  not restart it (EINTR), and an interrupted wait ends the pass, as on every backend that returns on EINTR, which
  `test-loops` now holds on each backend (select and kqueue retry it for the time left) -- and sees it in the ring (a
  cancelled poll's event there as the pass begins; a poll of an older generation completing while it sleeps) and holds
  the EINVAL fallback on a pseudo-terminal, served and refused (epoll answering ENOSPC: the cut), on every Linux build
  that keeps linux aio (its header, `io_getevents` and epoll) and whose kernel offers it (4.19 or later, `io_setup`
  granted a loop's fifteen events, asked of the kernel itself) -- there an order it cannot witness in five tries fails,
  and so does a linux aio loop that does not come up, asked twice; only a host with no pseudo-terminal or no
  `/proc/self`, or whose aio quota was taken meanwhile, skips what needs them --; `test-loops` holds the blocking pass
  in whichever order the scheduler gives, the ready descriptor and -- in a build without assertions -- the killed one,
  on a build with linux aio, which qev's own CI makes (its blocking leg was red there).

- **An interrupted wait of the event loop's select and kqueue backends waits for the time left (Huly QB-1283).** Both
  retry a wait a signal interrupts, bounded, and each retry re-armed the whole timeout: a handled signal of a shorter
  period than the timeout -- a profiler's SIGPROF, an interval timer's SIGALRM -- kept the wait from completing, and the
  pass returned about 255 periods late (7.7 s for a 0.4 s timer under a 30 ms signal); kqueue is macOS's default
  backend. A retry now waits for the time left to the deadline the loop sized the wait against -- its own time plus the
  wait, no clock read more on any pass; under an io collect interval (`ev_set_io_collect_interval()`, which nothing in
  qb sets), where the loop sleeps first, the clock read as the wait begins --, never more than the whole wait (a loop
  built without a monotonic clock reads the wall clock, which steps back: that step is absorbed, once per step, and the
  pass ends at most one whole wait past the retry that saw it), and whatever the deadline's value: one of 0 or less -- a
  wall clock at or before the epoch -- read as no deadline. qev's `test-loops` holds it: signals every 30 ms from 0.26 s
  into the pass, which ends at its timer, never later, one signal whose handler outlasts the deadline, and one in the
  wait that follows a collect interval's sleep; its `test-wallclock` steps the wall clock back while the pass waits
  under a signal every 30 ms, and puts it before the epoch.

- **Under an io collect interval, a pass of the event loop ends at its timer (Huly QB-1283).** Nothing in qb sets one; a
  program that drives `qb::ev` itself may (`ev_set_io_collect_interval()`): the loop then sleeps before it waits, and
  the wait that followed was the planned one less the sleep asked for, whatever the sleep took -- a signal that cut the
  sleep short ended the pass that much early, its timer unfired, and a sleep that overran ended it that much late. The
  wait is now what the clock leaves of the planned one. On io_uring such a pass ended early with no signal at all: the
  timerfd its wait arms is absolute, and was armed for the loop's time, which the sleep had left behind. And a pass that
  begins past the interval takes no sleep, which was handed on as a negative one: a loop built without a monotonic clock
  (qb's has one) read that pass's own wait as a clock jump, moved its timers by it and left the one due unfired --
  upstream libev's. qev's `test-loops` holds the first three -- the two whose signal is for the sleep judged on a try
  whose signal landed in the sleep, before the wait began --, its `test-wallclock` the wall clock stepped back in the
  sleep, a sleep that overran the planned block by more than a second, and the sleep not taken.

- **A blocking pass of the event loop on io_uring waits for its own deadline, not an earlier pass's (Huly QB-1283).**
  The backend arms its timerfd again only for an earlier deadline, so a pass an event ended leaves it armed for that
  pass's timer; when that timer was stopped or pushed back since -- an idle timeout each request moves --, the next
  blocking pass ended at the standing deadline, nothing told and its own timer unfired: a park that ended early, once
  per such deadline (upstream libev's rule). A pass now waits for its own deadline: the timerfd's expiry never ends it
  by itself, and one that came early has the wait made again for the time left, the timerfd armed for it -- two system
  calls on that path alone, none more on any other; a non-blocking pass costs what it did (the NOWAIT pass over a quiet
  socket measures 23.2 to 23.8 ns before and 23.6 to 24.0 ns after, two million passes five times). qev's `test-loops`
  holds it on two legs.

- **The event loop's raw system-call wrappers hand the kernel every argument, and read no register unset (Huly
  QB-1283).** On x86-64 with GCC or Clang, a loop built for size (`EV_FEATURES` without its code bit: `-Os` where no
  configuration pins it -- qb's pins it, so no qb build compiled this) makes linux aio's system calls through an `asm`
  block that loaded only as many registers as a call said it took and named the others unset: its four-argument wrapper
  loaded three, and the sixth argument was never handed to the kernel. It also evaluated each argument between the
  register loads, where a call -- a sanitizer's -- clobbers the caller-saved registers they sit in. The block is now a
  function of its own, never inlined: every argument evaluated before it is entered, every register loaded from its
  parameter, `errno` set for the kernel's errors alone. No such call existed and no CMake build compiled the block, so
  nothing ran it. qev's `test-linux-internals` is now built a second time for size (`linux-internals-size`) where linux
  aio's calls and the two wrapper checks go through that block, each wrapper called twice through the kernel.

- **`qb::io::cout()` and `qb::io::cerr()` mark every cut (Huly QB-1283, reviews 31-35).** A writer an exception left --
  its statement, or its scope, unwound by a throw since it was built: a field's `operator<<`, say -- or whose stream
  failed (an inserter could not insert, and every insertion after it, the newline too, did nothing) wrote the start of a
  line unended, which the next line written continued. It writes what it holds, then marks the cut: its unended last
  line ended with ` [cut]` and a newline, or, when the cut left no line unended -- nothing written yet, or a newline
  last --, the line `[cut]` of its own. The text and its mark are one string, read out of the stream's buffer into a
  string sized for both -- the one allocation, as the copy of the text was, and room for the mark only when the writer
  was cut short --, and written by one insertion: one write of the standard stream's buffer, which no other writer of
  that stream outside qb's lock (`printf`, a direct `std::cerr`) can land in the middle of -- what writes to the
  descriptor itself, a sanitizer's report, can still. Nothing is lost without a trace, as the crash reporters that write
  through `cerr` need; a writer built in a destructor an unwinding runs writes as before, and one a second throw cuts
  there is marked. A statement a coroutine left mid-way -- its frame destroyed while suspended --, or a writer that
  lives across a suspension and dies under another unwinding, is not told apart. Four cases pin it in
  `qb-io-test-unit-stdout-log-fallback` (statements a field's throw cut, mid-line, at once and after a newline; a field
  that fails its stream; writers cut short, `cout` and `cerr`, in a scope and in a destructor an unwinding runs), and a
  fourth counts the writes a cut line and its mark reach the standard stream with: one.

- **A QUIC endpoint whose transport failed arms no timer and writes nothing after it, and tells its close once (Huly
  QB-1283, reviews 6 and 7).** A transport the packet drain's flush failed -- a datagram the system refused at once: a
  broadcast address (EACCES), no route, a size the socket refuses -- was closed (`fail_transport()`: both watchers
  stopped, the socket closed, `on(connection_closed)` told), and the drain then went on: it set the io watcher of the
  closed descriptor again and re-armed the timer with the backend's next timeout. At the next PTO -- about a second for
  a client that never heard its peer -- the probe was written on the closed socket, the write failed (EBADF; WSAENOTSOCK
  on Windows), the transport failed again and `on(connection_closed)` was told again, at every PTO until the handshake's
  timeout; a `close()` made from the close's own handler, as qbm-http's HTTP/3 client makes one, was re-armed the same
  way. And every other packet drain wrote on the closed socket too (review 7): a `close()` after the failure -- the
  program's, or one from the close's handler -- closed the backend, whose CONNECTION_CLOSE the flush wrote on the closed
  socket: the transport failed again, its close was told a second time, and the backend's own close event a third; a
  later drain with a datagram pending did the same; so did a `close_connection()` or any close the backend queued after
  the failure, and `stats()` still counted the connection (review 8). The drain stops at a closed socket now, the flush
  drops what is pending there, the timer's handler reads one, as the io handler does, `close()` after a failed transport
  closes nothing of the backend again (a later `listen()` or `connect()` starts it anew), nothing the backend reports
  after it is dispatched -- its close again, and the rest of a batch's data, which admitted a session on the dead
  connection (review 9) -- nor, once a `connect()` from the close's own handler cleared the failure, the rest of the
  batch the drain held (review 10: it went into the new connection's registry, stream ids starting again; review 11: the
  same after a client's close the backend reported; review 12: the same after the backend was replaced --
  `set_backend()`, or a `close()` then `connect()` from a handler under the dispatch -- which now also clears qb's
  facades' stream sessions, `endpoint::backend_replaced()`, protected, new), no stream is opened on it
  (`open_*_stream_session()` throws), and `stats()` counts no connection nor stream. A `connect()` from the handler of a
  close the backend reported binds again with no `close()` first: the socket that close left bound is released (review
  12: it failed at the bind). A server's own close tells the close of every connection it ended -- the native backend
  reports them after the listener's, and qb's facades clear their whole registry at the listener's --; what else that
  batch carries is dropped, and the endpoint stays closed (review 12); a connection's close after its listener's is told
  only for a connection told connected (review 13). A `close()` under a dispatch leaves its closes to the dispatch's
  drain, and a `listen()` or `connect()` from the same handler -- or from the listener's close's -- comes before them: a
  start after a close begins another generation (review 13). It takes out what the backend, and the batch the drain
  tells, still hold of the one before: each connection a server was told connected and not told closed keeps its close
  -- its backend's, or one made then, with the listener's close's reason and code (review 14) -- told once the start's
  outcome is known, before anything of the new generation and never under the handler, the reap or the work after a
  drain that started again (review 14: told inside the start, a handler's exception left it unstarted; told under the
  drain's own hooks, the reap ran again inside them); the endpoint's own close -- a client's connection, a server's
  listener -- is superseded by the first backend start that returns, and told when none did -- the start returned false
  or threw before its backend started (review 14: dropped all the same, the application never heard of its connection's
  end; review 15: a start that failed, then one that started, told it on the new connection); each start's closes come
  after those an older one left untold (review 16: a start from one of their handlers put its own before them); the rest
  is dropped; the epoch moves and `backend_replaced()` clears what was built on the old connections, for a backend
  started again too (review 13: a backend replaced took those closes with it, and what was built on those connections --
  qbm-http's HTTP/3 connections, whose ids the next backend gives again -- stayed; one started again told them after the
  start, as the new connection's -- its own close closed it). A `connect()` or `listen()` from a handler the endpoint's
  own `close()` tells says false (review 13: the close ended what was started under it) -- a handler that must start
  again defers the start (`qb::io::async::defer()`), a call of its own -- it checks its `false`, must not outlive the
  endpoint, and may not run (the API page says how); only that close refuses one --
  a start's own telling takes it, as a drain's does (review 16: a start's failure queued behind kept closes was told
  with starts refused, and the reconnect from its handler said false). An operation that addresses a connection -- a
  send, a DATAGRAM, a credit, a reset, a stop, `close_connection()`, `close()`'s own close of the backend -- acts only
  on a backend a start returned on, and opening a stream before one throws (reviews 16 and 17: after a start that did
  not start, a fresh native backend told the close of a connection it never had; review 18: before any start it refused
  every DATAGRAM as its connection's close, and the endpoint, never started, was told closed). A client's own `close()`
  from a handler ends what its batch still carries, as a server's does (review 13: the closed connection's data was told
  after it). What the backend's own read or timeout throws -- an allocation building its packet -- is held, and the
  drains after it still run, the timer re-armed (review 13: nothing was written until a datagram came); a packet drain
  that throws arms the timer all the same -- what it queued before the failure leaves at the next writable event, and so
  do what the backend still wants to write and a credit it owes at the first failure of a streak, a failure that follows
  a failure being left to the timer -- armed no later than a backoff, 1 ms doubled at each failure of the streak to 1024
  ms at most, while anything waits --, whose drain carries the credit, and a new backend's first failure a first -- and
  is held: the call's event drain still runs, and a `close()` takes the packets of the backend it closed once more,
  unflushed -- its last write drops what the socket refuses, a datagram refused for its own size alone -- and holds what
  the backend's own close throws, as `close_connection()` does -- but for the first flush of a `listen()` or
  `connect()`, whose failure goes on at once (review 16: a start whose first flush threw never sent its Initial and no
  handshake timeout came -- it has started: its connection goes on, `close()` ends it --; a timeout's flush that threw
  left its connection waiting for a datagram; a client's failed read was lost; review 17: a `close()` whose packet drain
  threw left its closes in the backend for good, and what was queued before the failure waited for a read or a timeout;
  review 18: what a failed drain or a backend close that threw left in the backend was lost at the close, and what the
  backend still wanted to write waited for its timer; review 19: a close's retry that flushed told a client's close
  twice, a credit spun the loop under a lasting failure, the streak outlived its backend; review 20: a told client's
  later flush told its close again, a failure that lasted waited for the backend's expiry -- natively the idle one, the
  connection closed with its data unsent --, a close's retry drained a backend its handler put in place,
  `close_connection()` let its backend's failure skip the drains). A client whose close was told drops what the system
  refuses of what its close left, as the close's last write does, never failing a transport whose close was told -- a
  failed read releases it, nothing told again --, and its timer serves no deadline of that backend -- one put in place
  since is served, while the socket that close left keeps its rules until it closes or a `set_backend()` hands it over,
  what the close left written, to the new backend --; a timer pass that held a failure and left its backend's deadline
  in the past is tried again no sooner than a backoff and no later, at the instant that pass set, whoever arms the
  timer; a call that addresses a connection, at the top level too, drains what the backend queued before it failed, then
  lets the failure go on; events a failed drain gave back are drained again no later than a backoff -- or the failing
  pass's, when later -- and under `close()` once more before it returns (before this lot, ngtcp2's expiry stayed in the
  past after an idle close, and a client whose connection the backend closed spun its loop until the program closed or
  connected again; review 21: a told client's failed read told its close again, a backend put in place after it had its
  deadlines unserved, and a lasting failure of a timer pass ran at every loop pass; review 22: a set_backend() after the
  told close unprotected that close's socket, a call whose backend threw after queueing a close skipped its drains,
  events given back waited for the connection's idle deadline, and a failing pass ran at every read; review 23: re-armed
  from now at every arm, a failing pass was put off by every read and never ran under traffic -- ngtcp2's expiry with it
  --, a credit at the top level let a handler's exception go on in place of its refusal, a `close()` whose event drain
  failed once told nothing before the end, and the told socket's rules silenced a backend put in place after it). The
  native backend leaves a failed drain's attempt due (`wants_write()`), makes a close's event before it writes its
  CONNECTION_CLOSE -- every close is told whatever its write meets, and one whose event cannot be made closes all the
  same, its event made again after it --, closes every connection of a server past one whose close failed, gives back
  the packets and the events of a connection it could not take whole, parks a stream's chunks for credit whole or not at
  all, reports a queued close as due at once until it is drained, then no deadline, closes on a read's fatal error
  whatever its close's allocations meet, keeps a close whose event could not be made without allocating -- one queued
  straight from a read in CLOSING or DRAINING, an idle expiry or a fatal write too --, its text cut to 96 bytes at a
  UTF-8 sequence's start, due at once, a listener's too, and told with its own reason by the next drain or by whoever
  closes after it -- a `close()` under a failure that lasts through it is told by the next `close()` --, writes a
  CONNECTION_CLOSE on a DATAGRAM its configuration refuses (a transport INTERNAL_ERROR, as a stream's queue limit) and
  on a fatal packet write (INTERNAL_ERROR for an allocation, a qb callback's failure or a TLS failure that raised no
  alert, CRYPTO_ERROR with the alert where one was raised, else the code ngtcp2 infers; none before a client's first
  packet or with the packet numbers spent, the close told all the same), credits nothing for a stream it opened one-way,
  and serves every connection of a listener's timeout past one that threw (review 19: a failure before a drain's first
  packet left the data waiting for the idle close; a close that failed was told by no later close, a server's left its
  connections open and its listener's close unqueued; review 20: a queue limit's close that failed at its packet was
  never told, every later close returning at the closing mark; a server's events pushed one by one lost the rest of a
  connection's past a failure, received bytes and its close; a stream's chunks parked one by one left moved-from chunks
  in the writer's queue, or an empty parked list later sends joined ahead of the older chunks; review 21: a close whose
  event could not be made closed nothing on the wire, and a close a start's own first flush queued was told by nothing;
  review 22: a read built its reason before its close -- that allocation failing, nothing closed --, and a close whose
  event could not be made even again was told only by the peer's next datagram, as a close it received, or by the idle
  expiry; review 23: a close made after a kept one took its place, a close queued straight from a read or a timeout kept
  nothing -- the peer's close told by the idle expiry, its reason lost --, a listener's kept close was never due, the
  kept text could end inside a UTF-8 sequence, a fatal write and the DATAGRAM refusals closed nothing on the wire, a
  one-way stream's credit closed the connection, and a listener's timeout stopped at the first connection that threw).
  `qb::io::endpoint`'s copy is `noexcept` (a `memcpy`): a QUIC `packet` moves without throwing, and a list of them grows
  without copying each payload. On a live endpoint `set_backend()` announces nothing: whoever calls it clears what was
  built on the old connections. After a `close()` it takes out what the old backend holds as a start does -- each
  connection's close kept, the endpoint's own gone with the replacement (review 14: under a dispatch they went with the
  old backend) --: an endpoint of one's own built on the old connections -- qbm-http's HTTP/3 server and client -- is
  closed first. A client's failed read fails its transport, as a failed write does -- once what was read before it is
  drained --, and a reconnect from its close's handler is taken (review 14: it went through `close()`, which refused
  that reconnect and told an application close of code `(uint64_t)-1`); the read takes the largest UDP payload, an IPv6
  datagram's 65527 bytes, and on Windows what a read reports of one datagram -- WSAEMSGSIZE, the ICMP reports
  WSAECONNRESET and WSAENETRESET -- drops that datagram, never a client's transport (review 16: past IPv4's 65507 bytes
  a datagram was truncated on Linux and macOS, and failed a Windows client's transport); a close writes once more what
  its first write left unsent -- its CONNECTION_CLOSE behind the write budget or an EAGAIN --, and so does a start after
  a close the backend reported; a peer that refuses its own costs the others nothing (review 14: dropped, the peer timed
  out; review 15: the first refusal dropped the rest); a transport that fails while closes of the generation before wait
  queues its close behind them, as the endpoint's own (review 14: told before them; review 15: told nested, it reached a
  start their handlers made); and a drain run from the reap or the work after a drain stops where closes wait -- at its
  beginning, or once a start under it kept them -- and leaves them to that drain, which passes again after them (review
  15; review 16: one begun with nothing waiting told them under the hook). A session type of one's own that the
  application holds past its connection's end is the application's to drop: nothing tells it its stream is gone, and a
  flush of it acts on the stream of that id of whichever connection the id names then; a facade of one's own clears its
  registry at the listener's close and in `backend_replaced()`, and tells its own handlers nothing of an event once
  `transport_epoch()` moved under it (review 13). Witnessed with the fake backend (a timeout due at once, a probe
  written at each: told twice before;
  `QuicAdapterEndpoint.AFailedTransportsCloseIsToldOnceWhateverClosesOrDrainsAfterIt`, its `close()` the native
  backend's) and natively (`QuicHandshakeLoopback.AClientWhoseFirstDatagramIsRefusedIsClosedOnceAndArmsNoTimer`: a
  client of 255.255.255.255, told its close once past its first PTO, and once after its `close()`).

- **A native QUIC backend refuses a second start (Huly QB-1283, review 11, pre-existing).** The endpoint refreshes
  after `close()` a native backend it made itself; one the caller attached (the constructor, `set_backend()`) it reuses,
  and the native backend's `start_client()` built a new ngtcp2 connection over the first -- which leaked -- keeping the
  first one's queues, offsets and events: the old connection's data could go out, and its events be told, on the new
  one. A second `start_client()` or `start_server()` of a native backend throws `std::logic_error` -- attach a fresh one
  first --; a start its own validation refused (an ALPN list, the server's TLS files) opened nothing and does not
  count: the backend can be started again, as it was (review 12: a refused server start left server state, and a
  client start on that backend read as a server). `connect()` and `listen()` close the socket they bound when the
  backend's start throws, so the next attempt binds again, and replace an endpoint's own backend then (review 12: one
  whose start threw past its validation refused every later start). Witnessed natively
  (`QuicHandshakeLoopback.ANativeBackendTheCallerAttachedRefusesASecondStart`,
  `AnEndpointsOwnNativeBackendWhoseStartThrewIsReplacedAtTheNextConnect`,
  `ANativeBackendWhoseServerStartItsValidationRefusedConnectsAsAClient` and
  `AListenWhoseStartThrewLeavesItsPortFreeForTheNext`; `QuicHandshakeNativeBackend`'s
  `RejectsInvalidAlpnBeforeOpeningNativeResources` and `ValidatesServerTlsConfiguration` start one backend again after
  each refusal).

- **A flush or a finish of a QUIC stream session made under one of its own sends sends its output once (Huly QB-1283,
  review 7).** The hand-over sent the session's output and freed it only once the send returned. A hand-over of the
  same session that a handler under that send made -- a flush or a finish of it from the ack or the close the send's
  drain delivers -- sent the same bytes again, then freed and reset the output; the outer hand-over then freed them
  past the output's end, and `reorder()` moved a negative length: twice on the wire, then a heap overflow. The chunk
  leaves the output before its send now, and its buffer goes back to the output after it when nothing was written
  meanwhile -- no allocation per chunk; the output is emptied after the move, which an output type of one's own may make
  a copy (its bytes were sent again at every pass, never ending: review 8) -- and a session such a hand-over ended is
  no longer told `on(event::eos)` after its `on(event::disconnected)` (review 8). Witnessed by
  `QuicAdapterServer.AHandOverOfASessionUnderItsOwnSendSendsItsOutputOnce` (the process aborted before),
  `QuicAdapterServer.AnOutputOfOnesOwnWhoseMoveCopiesIsSentOnce` and
  `QuicAdapterServer.ASessionEndedUnderItsOwnSendIsNotToldEosAfterItsEnd`.

- **A QUIC server-associated stream session that ends forgets itself, not the session its ids name by then (Huly
  QB-1283, review 7).** Its `dispose()` handed it back to its server by its ids (`disconnected(connection, stream)`),
  which erased whatever the registry held under them: on a connector that reconnected -- its connection id is 0, its
  stream ids start again -- the new connection's live session, freed, and the pointer `open_*_stream_session()` had
  returned left dangling. It hands itself back (`io_handler::disconnected(StreamSession &)`, new), and the registry
  forgets it only when it holds it, through the id form, which a facade may still override; a facade that declares
  the id form hides the new one, and `dispose()` calls the id form as before. A session type with a stream id alone is
  the id forms' connection 0 (the new form read its connection id, and such a type no longer compiled: review 8).
  Witnessed by `QuicAdapterServer.AServedSessionThatEndsForgetsItselfNotTheSessionNowUnderItsIds` and
  `QuicAdapterServer.ASessionWithNoConnectionIdIsForgottenByItsOwnFormOfDisconnected`.

- **A `qb::test` expectation ends with the scope it is asked in, and an asker that is killed is told so (Huly
  QB-57).** `expect` and `expect_none` asked the probe in a scope of the asker's own -- its actor's, and its watch
  of the probe -- whatever context they were given. A part of an asker's work that had a scope of its own
  (`ScopedCoroContext{this, context().child_token()}`, the use `child_token()` is documented for) and cancelled it
  did not end its expectations: a window of an hour ran its hour, where a `sleep` in the same scope ended at once.
  And the context was taken for proof that the asker lived: an asker killed while it expected in a scope that was
  not its actor's read, in the actor that was gone, the watch it kept of its probe (ASan: use-after-poison), and was
  told two passes later that its probe had ended "without a word" -- the probe was alive. An expectation is now
  asked in a child of the scope of its context, cancelled too by the asker's own scope and by its watch of the probe
  (`detail::expectation_scope`): the caller's scope ends it with `cancelled_error`, and its waiter is withdrawn from
  the probe; the asker's kill ends it whatever scope it was asked in, and is told as such -- while the asker is
  there to be found: a coroutine that outlives its reaped actor and expects again in such a scope finds no `Asker`
  at the id, and `std::logic_error` says so (the kit cannot tell an id that held an `Asker` once from one that never
  did). After it resumes, the
  expectation knows that its asker lives by a copy of the asker's own token, and reads the watch through a state the
  asker shares with it (`detail::watch_state`): nothing reads the actor, which may be gone. Proven by
  `TestKit.AnExpectationEndsWithTheScopeItIsAskedIn` -- the asker cancels its scope once the expectation is sent;
  the expectation ends `cancelled_error`, and the fill sent next goes to the next expectation, not to the waiter left
  behind -- and `AnAskerKilledWhileItExpectsInAScopeNotItsActorsIsToldItWasCancelled`, both red on the kit as it
  was (the window held; the asker was told its probe was gone), green under ASan and UBSan, and by six mutants: a
  caller's scope that ends nothing, an asker's kill that ends nothing in a scope not its own, a watch that ends
  nothing, a scope not its own taken for the asker alive, no withdrawal when the caller's scope ends it, and the
  caller's scope read as the watch. Found by the review of the six entries below (round 10).

- **No expectation outlives its probe, and an actor that cannot hear an answer is refused where it expects:
  `qb::test::Asker` (Huly QB-57).** An expectation sets no deadline, so whatever can leave one waiting for ever has to
  be closed where it starts. Three ways were left. A probe ended by `kill()` called on it through a handle runs none
  of its handlers and tells nobody, and the kit's driver acted on its watch of a probe only when a core had stopped:
  the scenario waited for the watchdog. An asker that was not the kit's driver watched nothing: on a probe whose core
  stopped on an error, or one stopped with an engine whose signal that asker ignored, it waited for as long as it
  lived. And an actor that never registered the kit's exchange never heard an answer at all -- a dead letter on its
  core -- where the asker's own clock once came back empty after the window. `qb::test::Asker` (new) is the actor that
  expects: it registers and routes the exchange, and it watches every probe it expects on. A watch is answered
  whatever ended the probe, behind all that its core had sent, and the expectations of that asker on that probe then
  throw `probe_gone_error` -- told three passes later, so an asker that stops with its probe is still told nothing
  (the entry below). That is for an asker that is active: a core holds back what reaches an actor whose `onInit()` has
  not returned, a watch's answer with the rest, and replays it in order once the actor is active -- the order a watch
  promises -- so while an `Asker` is activating the watch ends none of its expectations: the answer is replayed when
  the `onInit()` returns `true`, and ends then one still waiting, which a coroutine spawned there asked; the
  `onInit()`'s own ends with the probe's own answer (a killed probe's included), the asker's kill or the activation
  deadline, and `AnExpectationAskedInAnOnInitIsNotEndedByTheWatchOfItsProbe` pins it (the reviews that followed found
  the claim stated without that limit, then the limit stated too wide). The kit's driver is an `Asker`; an actor of a
  test that expects itself derives from it instead of `qb::Actor`, and `expect` / `expect_none` from any other actor
  throw `std::logic_error` where they are called, nothing sent. For a test written against the kit as it was: an asker
  that registered `qb::test::detail::Expectation` by hand derives from `Asker` and drops the registration and its
  handler, and one that registers `qb::DownEvent` for itself hands the ones it does not expect to `Asker::on`. Proven
  by four cases. A probe ended through a handle under a window and an expectation of the scenario: both waited for the
  watchdog. An asker that is not the driver, on a probe whose core stops:
  `AnExpectationOfAnotherActorOnAProbeWhoseCoreStopsGetsNoVerdict` pinned that it waited, it is told now, and the case
  is `AnAskerThatIsNotTheDriverIsToldWhenItsProbesCoreStops`. An asker that outlives the stop of its engine. And an
  actor that is no `Asker`, refused by both calls. (A fifth, an `onInit()` that expects on a probe of its own core
  added after it, could not fail -- the watch's answer it was meant to rule out is held back until the `onInit()`
  returns -- and is gone.) Six mutants are caught: an expectation that only a core's stop ends, a watch that only the
  driver holds, each of the two ends read as the other, a stranger left to expect, and an asker known by its id alone;
  the forty-three of the asker's fix and the ten of the two beside it are caught again on this header, fourteen of
  them re-pointed at the code that moved into `Asker`. Two of those were caught again only once their cases read WHO
  told the expectation, since the watch now gives the same verdict by another way: a census that refuses nothing (the
  expectation is sent, and the watch of a probe that is gone answers it -- the cases read that the census refused it,
  nothing sent), and an expectation of an asker being killed that is not told it is cancelled (its actor is gone when
  its coroutine resumes, and so is its seat: it was told it is no `Asker` -- the case reads what it threw).

- **An asker that the stop of its engine has not reached is no longer told that its probe is gone (Huly QB-57).** An
  engine stops one core at a time. A probe's core could have read the stop and reaped the probe while an asker on
  another core, in a pass that began before, had not: an expectation asked then found no probe in the census and threw
  `probe_gone_error` at once. Out of the `spawn` body of an actor that is not the kit's driver nothing catches it, and
  the core reports it: a `CRITICAL` line on stderr in a run that had gone well, for a probe that had only stopped a
  pass ahead of its asker. A probe found gone is now told two passes of the asker's core later (`detail::gone`, on a
  request deadline: a pass of the core, never a pump of its loop) and only to an asker that is still there. A stop is
  a signal, and a core hands a signal to its actors in the receive of the pass that reads it: two passes after the
  probe was found gone, a stop that took the probe has reached the asker, which is cancelled like any actor that stops
  -- `cancelled_error`, which a `spawn` body ends on in silence. An asker that is not stopped is told the probe is
  gone, as before, with no window waited -- one still there when those passes are over (three when the watch answered:
  the cancelled expectation resumes a pass later), because it ignores the stop or handles it and ends later
  (`AnAskerThatHandlesTheStopAndEndsLaterIsToldItsProbeIsGone`): such an asker catches the error, or its `spawn` body
  prints it. One that ends within those passes is cancelled; the last actor of its core is not resumed at all. No
  count of passes from the stop is promised. The same holds for an expectation that a core's stop ends under a
  scenario. Proven by `TestKit.AnAskerTheStopOfItsEngineHasNotReachedIsNotToldItsProbeIsGone`: an asker holds its core
  from before the scenario lets the engine stop until the probe's core has reaped the probe, then expects, and the
  case reads stderr -- the line was printed in 6 runs of 6 on the kit as it was, in none of 10 after. Three mutants
  are caught: the telling at once, one pass instead of two, and an asker told although it is cancelled.

- **Two cases of the test kit are ordered by events, and no longer fail on a kit that is right (Huly QB-57).**
  `TestKit.AnEventThatReachedTheProbesCoreBeforeItsDeadlineIsNotAnsweredAsNone` armed two windows of 300 ms and
  held the probe's core a pass later: a host that stalled 300 ms in that gap ended the windows first -- a "none" the
  probe was right to give, and the case took for the defect. The windows are now armed in the very pass that holds
  the core: a first hold keeps the probe's core from reading anything until both expectations and a second hold are
  in its mailbox; the second comes back through the core's own pipe, which a core reads after its loop has started
  the coroutines that time the windows and before its mailbox; a third, read in that same pass, lasts until the fill
  is in the mailbox and both windows are over. The core turns no pass in between: no stall can end a window ahead
  of the fill. `ALoanOutlastsAStallOfItsAsker` gave the expectation that takes the fill four seconds to see it
  recorded; it sets no deadline now, and the four seconds of the second are a wait that "none" ends whenever they
  pass. Neither assertion changed: the first case fails 6 runs in 6 with the probe's deadline answered on its first
  lap again, the second with the loan's expiry put back, and neither fails in 144 runs with the process stopped 300
  to 900 ms at a time. The suite's other waits that only order events -- for a fill a case caused, a report, a death
  -- had windows of one to ten seconds, under watchdogs of ten to thirty, and one case bounded the time an arrival
  took to answer `expect_none` (15 s): a host stalled that long failed a kit that was right. They have no window of
  their own now (`qb::duration::max()`); the watchdog ends a case that is broken.

- **An expectation asked in an `onInit()` ends with its core's activation deadline: stated, and four cases of the kit
  no longer fail on it (Huly QB-57).** `qb::test::expect` sets no deadline of its own, but a core fails an actor whose
  `onInit()` has not returned when its activation deadline passes -- five seconds by default, counted from the first
  suspension of that `onInit()`: the actor's scope is cancelled, the expectation throws `cancelled_error`, the actor
  is removed. The header and the guide now say so, with the remedy (`qb::VirtualCore::activation_deadline_ns`, or a
  spawned coroutine), and `TestKit.AnExpectationAskedInAnOnInitEndsAtItsCoresActivationDeadline` pins it: a deadline
  of 200 ms, a window of an hour on a quiet probe, and the actor's death heard. Four cases of the kit's own suite
  expect from an `onInit()` and ran under those five seconds: with the process stopped once for 5.2 to 5.6 s, 20 to 80
  ms after its launch, they failed 6, 12, 12 and 12 runs in 12 on a kit that was right (and the case of the entry
  below, 12 in 12). They now run under an activation deadline of ten minutes -- longer than any stall they have to
  outlast, still an end for a case that is broken: none failed in 12 under the same stop.

- **`qb::test::TestProbe<qb::SignalEvent>` is refused at compile time (Huly QB-57).** A probe registers a handler for
  each type it records, and for `qb::SignalEvent` that handler took the place of the one that ends an actor when its
  engine stops: the probe recorded the stop and stayed, and `TestKit::run()` never came back from its join.
  `TestProbe` is now constrained (`detail::never_recorded`): a probe of `qb::SignalEvent` is no type, and
  `TestKit::probe` refuses it where it is called. The kit's own exchange, refused until now by a `static_assert`
  inside the class -- which no `requires` can see -- is refused the same way, and so are the probe's three other
  messages (its deadline reminder, an acknowledgement, a withdrawal): its handlers of them are not templates and
  took every one, so a probe of one of them compiled and never recorded anything (the review that followed).
  Witnessed at namespace scope in the kit's test file: `static_assert(!a_probe_records<qb::SignalEvent>)` and one
  per message, beside the engine's events a probe may record (`qb::DownEvent`, `qb::KillEvent`). That file did not
  compile against the kit as it was (three assertions, then three more for the messages), and each refusal taken
  out again is a build that fails on its assertion. The review after that found three more ways through, closed the
  same way (`detail::recordable`): the engine's other default events but `qb::KillEvent` -- a probe of
  `qb::PingEvent` answered no `qb::ping`, by the mechanism that made `qb::SignalEvent` hang; a type named twice --
  `TestProbe<Filled, Filled>` recorded into one queue and was expected from the other, and a fill sent was never
  yielded; and a `const` or reference spelling, which passed the refusal of the type it spells. Nine more
  assertions, red on the kit before them.

- **A `qb::test::TestKit` whose engine refused to start no longer holds its probes' ids once its run is over (Huly
  QB-57).** A kit announces a probe to the census as it adds it, and a core that refuses to start -- an actor whose
  constructor throws -- builds none of what follows that actor. The announcement of a probe behind it stayed until
  the kit itself was destroyed: the run was over, nothing would ever answer at that id, and the next kit that added a
  probe there got `std::logic_error` -- where, after a run that had built its probes, the same call worked. `run()`
  now ends what its kit announced, on every way out of it: a probe no core built leaves the census as the run
  returns, and the destructor does the same for a kit that never ran. Proven by
  `TestKit.AStartThatWasRefusedLeavesNoAnnouncementBehind` -- a second kit, built while the first is still alive, is
  given the same id, and the expectation an `onInit()` of its own asks there is answered -- red on the kit as it was,
  and by one mutant. Found by the fifth independent review of the kit.

- **`qb::spawn_on` returns the `Spawner`'s answer, never a timeout of its own (Huly QB-54).** `spawn_on` asked the
  target core's `Spawner` with a deadline of its own -- the timeout plus a grace of 250 ms -- and read its expiry as
  `unreachable`. On a target core that stalled past it, the `Spawner` created the actor, the actor ran, and the caller
  had been told the core could not be reached: an orphan whose id was lost. On the caller's own core the two came due
  in one pass after a stall, and a core checks its request deadlines before it reads what it was sent. Both in 3 runs
  of 3 with the core held 600 ms under a timeout of 100 -- the class of the test kit's own timeout, one pattern over.
  The caller now sets no deadline: the timeout is the `Spawner`'s wait for the actor's `onInit()`, on the target
  core's clock, and `spawn_on` returns what the `Spawner` answers, however late. The `Spawner`'s own wait had the
  fault one hop over -- a core held past the timeout reads the wait's deadline before it runs the turn that ends the
  init -- and reported `not_ready` an actor that was active: the answer now says what the actor is when it is written,
  whatever the wait saw -- `not_ready` too for one that ended itself first. `unreachable` is a fact: no `Spawner` took
  the request, and nothing was created. The `Spawner`s of the process are in a census (`detail::spawner_census`), each
  under the service id `spawn_on` computes for its core and under its birth. None there -- none added, or a core the
  engine does not run -- is answered at once, with nothing sent (a timeout of zero used to wait for it until the
  caller was killed). A request is stamped with the last birth, and a waiting `spawn_on` reads every 100 ms, at the
  head of a pass, whether a `Spawner` it was sent to still exists: one built on the core afterwards was not asked, and
  creates nothing for a request older than itself. When none is left, `spawn_on` returns what the request it shares
  with the `Spawner` says -- `not_ready` and the id when an actor was created, by a `Spawner` that then ended with its
  core, on an error there, or with its engine, its answer unsent; `refused` when one took it and its core admitted
  nothing, the refusal unsent; `unreachable` otherwise. What a `Spawner` had sent is read first. One that is killed
  answers the requests still waiting, with the id -- it used to answer nobody -- creates nothing more, and leaves the
  census only once every core it told what an actor is has read what it was sent: each is asked, in the pipe the
  answers took, the death watch of an id nobody holds there -- a question the core itself answers when it reads it,
  and which this core answers for one that has stopped. Its own core is asked too: that answer is the pass it waits
  before it ends, and the kernel's, so nothing of its ending is left as a dead letter if it is ended at once
  meanwhile. (A core it only refused, or told `unreachable`, is not asked: the caller reads the same from the request.
  A request read in its last pass is answered by nobody: a raw `qb::ask` of a `Spawner` needs a deadline of its own.)
  Its answer has been read by then, however slowly the caller's core reads. A `Spawner` that ends at once -- a
  terminal signal, a `kill()` called on it, its core stopping on an error -- answers nothing more and waits for
  nobody; what it had pushed may still be on its core. The caller reads it gone and concludes one pass later, its
  mailbox read to the end in between -- both at the head of a pass, where a reading from a timer could fall in the
  core's park or under a pump of its loop, with no receive before the verdict -- and returns what the request says. A
  caller that does not register `qb::SpawnRequest` hears no answer once it is active, and `spawn_on` no longer invents
  one: it waits for as long as the `Spawner` lives -- then returns `not_ready` and the id -- where it returned
  `unreachable` 350 ms later with the actor alive. The request leaves at the caller's next pass -- a request deadline
  of zero (`detail::core_wait`), which no pump of the loop resumes: from an `onInit()` every core has built its actors
  by then, the target's `Spawner` included, whatever another `onInit()` of that core runs meanwhile. A caller killed
  meanwhile is told so (`cancelled_error`) when that pass resumes it, whatever the census says. One limit stays, which
  the kernel alone can lift -- it knows the engine of the calling core, and this change adds no accessor to it: two
  engines alive at once in one process that both run a `Spawner` on the same core index hold the same id, and a
  `spawn_on` whose own engine has none there, or whose `Spawner` ends without answering it, waits for as long as a
  `Spawner` of the other engine born before the request lives. What it costs, measured on an M4 (Release). A call: 432
  ns before and 597 ns after to another core, 227 and 490 on the caller's own (3000 spawns in a row of an actor whose
  `onInit()` returns at once, 30 rounds a side over six runs interleaved, medians). A pass of the caller's core while
  a call waits: spinning, 33 ns with nothing waiting, 37.2 before -- the ask's own deadline was armed -- and 43.1
  after, for one call or 64; parking (a latency of 1 s), one pass a second before and about 12,000 after -- ten
  readings a second, each for the core's idle spin, 50 us. The census read itself is 5 to 7 ns (72 ns with four
  threads reading it at once); the rest of a call is the race -- the request, the watch and the `when_any` that runs
  them, a deadline armed and disarmed -- and the pass the request waits for. `detail::spawn_reply_grace` and
  `detail::add_saturating` are gone, and the factory a request carries guards its one construction with an atomic: a
  `qb::SpawnRequest` copied to two `Spawner`s shares it between two cores. Thirty-three cases join
  `qb-core-test-system-spawn-on` (45): the two stalls, held from inside the request by a constructor that takes 600
  ms; a `Spawner` killed under a request and ahead of one, its answer read before it leaves the census (6000 events
  queued ahead of the answer for a consumer that takes 150 us each: one kill, and two with two cores answered), a
  request that reaches a killed `Spawner` and creates nothing, a wait that ends in a killed `Spawner`'s last pass and
  leaves no dead letter, a settlement read behind the kill that answered its request, a `Spawner` killed beside a core
  that has stopped, with events for it that will never leave, and one waiting for a core that stops under it; a
  `Spawner` killed and ended at once in that pass; a request answered once, by its kill or by its settlement,
  whichever came first; a death nobody asked about, pushed or forwarded to a `Spawner` that serves; one ended at once
  -- a core that stops on an error with an actor created, with the request behind the event that stops it, with a
  refusal that never left; an engine stopped under a request; a terminal signal in the pass its actor became active;
  an answer that left before its `Spawner` ended at once, read before the `Spawner` is read as gone -- the caller's
  thread held inside a pass ahead of its reading, then the caller on a core that parks, then inside a handler that
  runs its loop -- a `Spawner` built after a request was sent, and one of another engine born later at the same id; a
  target core held past the `Spawner`'s own timeout, and an actor that ends itself before its answer is written; a
  settlement nobody's wait sent; a spawn from an `onInit()`, and beside an `onInit()` that runs its loop; a caller
  killed before its request leaves; a request copied to two `Spawner`s; the census alone. Four cases move: a core
  without a `Spawner` no longer asserts that 100 ms passed, and asserts the same of a timeout of zero and that no dead
  letter was sent, on either core; the caller that registers nothing races its `spawn_on` against the actor's own
  hello instead of reading `unreachable`; the activation deadline's case drops its upper bound of 2.5 s and waits for
  an init of an hour; the async init's sets no deadline at all -- the last two went red under a host stall of 3 s and
  of 5.3 s. Twelve of the 28 that build unchanged on the pattern as it was are red there, 3 runs in 3 -- the two
  stalls, a core without a `Spawner` under a timeout of zero, the caller that registers nothing, a `Spawner` killed
  under a request and a request behind its kill, a core that stops on an error (twice), an engine stopped under a
  request, a signal in the pass the actor became active (the old wait outlived its `Spawner` and answered `spawned`,
  where `not_ready` and the id are read now), a target core held past the `Spawner`'s timeout (through the caller's
  own deadline), an actor that ends itself before its answer (the old answer said what its wait had seen) -- five of
  them at the watchdog: a `Spawner` that was killed or whose core stopped answered nobody, and a core without one was
  waited on for ever under a timeout of zero. The other seventeen read what this change adds. Forty-one mutants are
  caught. Five independent reviews of this change's earlier forms found, the first, the killed `Spawner` read as gone
  with its answer still on its core, the spawn from an `onInit()` sent by a pump of the loop, the second `Spawner`
  waited on for ever, the engine's stop and the held timeout; the second, a second kill that ended the `Spawner`
  early, a `Spawner` that never ended beside a core that had stopped -- it waited for its own core to have nothing
  left to send, and an engine shut down by kills hung -- and a dead letter when a signal ended it; the third, a killed
  caller told `unreachable` where no `Spawner` was, a refusal lost with its core read as taken by nobody, and a
  serving `Spawner` ended by an event of an ending nobody had started; the fourth, a reading made from a timer -- in
  the core's park, or under a pump, with no receive before its verdict -- a killed `Spawner` ended by a `DownEvent`
  that anybody had pushed, and an answer that trusted what its wait had seen; the fifth, a `DownEvent` forwarded from
  somebody's watch of a core counted as that core's answer, the `Spawner`'s own farewell left as a dead letter when it
  was ended at once in the pass of its kill, and "answered once" pinned by no case: each is fixed here, with its case
  and its mutant.

- **An event a `qb::test::TestProbe` lent is no longer served twice when its asker reads late (Huly QB-57).** An
  event the probe answers with is lent until its asker acknowledges it, and the loan timed out after two seconds
  (`detail::lend_hold`): the event went back to its queue. Under an asker whose core stalled past them -- a handler
  that holds it, a host that stops -- it went back while that asker still read its answer, and the next expectation
  was served the same event: one fill sent, two expectations yielding it. A second clock of the kit that changed
  what a test observes, the class of the asker's own timeout. A loan now ends by an event and by nothing else: its
  asker acknowledges it, withdraws its expectation, or is gone (the probe watches it). An asker that reads its
  answer late still has it, and one that takes an event and never acknowledges it keeps it for as long as it lives.
  `detail::lend_hold`, `detail::LendExpired` and the memory of expired loans are gone. Proven by
  `TestKit.ALoanOutlastsAStallOfItsAsker` -- the asker's core held 2.5 s behind the probe's answer, one fill, two
  expectations, the first read 2.5 s and more after it was lent -- 3 runs in 3 red on the kit as it was and with the
  asker's fix alone, green with this one. It takes the place of the case that pinned the expiry
  (`AnAcknowledgementAfterItsLoanExpiredTakesTheCopyGivenBack`: there is no expiry to acknowledge after).
  `AnAcknowledgedEventDoesNotComeBack` waited out the hold to see that nothing came back; it now kills the asker
  that acknowledged, the one event left that gives a loan back. No other assertion moves. Six mutants are caught:
  the expiry put back, an acknowledgement that ends no loan, and four that keep a loan or a waiter its event should
  release.

- **`qb::test::expect` and `expect_none` return the probe's answer, never a timeout of their own (Huly QB-57).** The
  two asked the probe with a deadline of their own -- the probe's wait plus a grace of 250 ms -- and read its expiry
  as an answer: `expect_none` returned `false`, "an event arrived", and `expect` an empty optional, "none did". On a
  host that stalled past the wait plus the grace, the probe's timer and that deadline came due in one pass of the
  core, which checks its request deadlines before it runs its timers and reads its mailbox: the timeout ran first, and
  a quiet window answered late by a live probe was read as an arrival, an event the probe held as none. Seen on the
  Windows lane (`TestKit.TheAnswerToTheProbesOwnWatchIsNotRecorded`, 994 ms for a case of 300). On an M4, with the
  process stopped 400 to 700 ms at a time, 50 to 250 ms apart, seven of the kit's 27 cases failed -- 10 to 15 runs in
  24 each on one measure, six of them 8 to 20 on a reviewer's, and 48 in 48 for the shortest once a stop landed inside
  it -- and none in 48 once fixed; stops of 20 to 120 ms and 48 parallel copies never showed it, a stall has to
  outlast the timeout it is meant to beat. The probe's clock is now the only one: the asker sets no deadline
  (`qb::ask` with no timeout) and returns what the probe answers, however late a stalled host delivers it. The window
  stays what it was, wall time on the probe's core: an event that did not exist yet when it ended may be late, as with
  any timeout. An asker that waits for the probe alone must never ask an id nothing answers from, and must never take
  a probe that is gone for an answer: `expect` and `expect_none` throw `qb::test::probe_gone_error` (new), since a
  test asserts "arrived" or "none" and no return value is safe for both. The kit keeps a census of the probes of the
  process (`detail::probe_census`): a `TestKit` announces a probe as it adds it, a probe enters it in its constructor
  otherwise, and `expect` reads it before it sends -- it throws at once for an id no live probe holds, a probe that
  ended or an id that never was one's, which the kit cannot tell apart. A probe's id is its engine's own and nothing
  an expectation can read names its engine, so the census holds one probe per id: a second -- a probe of another kit,
  or of another engine, alive in the same process -- throws `std::logic_error` where it is added or built, where it
  used to be taken for the first, and to refuse its expectations when either ended (an independent review's measure: 5
  runs in 5). An announcement is its kit's alone -- a probe says which kit adds it -- so a probe another engine builds
  at an announced id does not take it, and a kit's driver is known by its id and its thread, so an actor of another
  engine at that id is not taken for it. A probe that a `qb::KillEvent` ends closes in the census, tells the
  expectations waiting on it, and stays up until the ones already sent have arrived and been told the same, or their
  asker is gone: the census counts each as it departs, by asker, and the probe watches the askers it waits for. A
  probe on a core that stops on an exception out of a handler can say nothing, that core's pipes are not flushed --
  and an expectation that times nothing then waited for the watchdog, ten seconds by default where the old deadline
  gave up after 350 ms (the same review). The kit's driver now watches every probe its scenario expects on: a watch is
  answered when a core stops, behind everything that core had sent, and the scenario's expectations on that probe
  throw `probe_gone_error` then. An asker that is not the kit's driver is not told, and waits: the kit requires
  `qb::DownEvent` of no actor but its own. A probe stopped with its engine says nothing, its askers stop with it: an
  answer from its destructor was tried, and it reached a driver the same stop had reaped -- a dead letter of the kit's
  own exchange in every run a watchdog ended -- while a scenario whose core read it first was reported as having
  thrown it. The next `expect` on a probe that ended throws at once. A probe that records `qb::KillEvent` records the
  ones it is sent, as before. The probe's own clock had a hole of the same kind. Its deadline is a reminder it sends
  itself, and a core reads what it sent itself before what the other cores sent it: after a stall of the probe's core,
  an event that had waited in its mailbox since before the window ended was recorded after the probe had answered
  "none" -- 20 runs in 20 with that core held by the scenario, 27 in 30 under a stall of that thread alone (an
  independent review's measure). The reminder now comes round twice and is answered on its second lap, behind what the
  mailbox held for the probe. `detail::reply_grace` and the kit's `detail::add_saturating` are gone. Thirty-one cases
  join `qb-core-test-system-testkit` (61). Two hold the probe's core in a handler for 600 ms once the window runs,
  under an `expect_none` of 100 ms, on the asker's core and on another; one holds the asker's ahead of an `expect` of
  an event already recorded; all three failed 20 runs in 20 on the kit as it was. One reads that the asker's core
  holds no request deadline while an expectation waits; one holds the probe's core over a fill and both windows, one
  over an order whose fill is caused there afterwards -- yielded once, to the expectation or behind it; one expects
  from an `onInit()` on a probe whose core is still building (an arrival on the kit as it was, the asker's clock gone
  by). The others pin the probe that is gone: killed under expectations of two types, on its core and across; the run
  that ends on that error; killed ahead of expectations already sent (on its core and across cores); telling the ones
  waiting while one is still on its way; not outliving an asker whose core stopped with an expectation in its pipe; an
  asker being killed that counts nothing; ended; a race won by the error; never a probe (an actor, the null id, a
  broadcast); added through the engine; a second probe at an id a live one holds or a kit announced, by a kit, after a
  kit that ended, and in a second engine; a driver known by its thread; stopped with its engine (no dead letter), and
  by another actor's stop (no error for an expectation that waits); stopped with its core on an error (the scenario
  told, another asker not, a forged notice ignored, and the refusal after); an asker killed under its expectation
  (`cancelled_error`); the probe of `qb::KillEvent`. Ten older cases ordered a death, a loan or an arrival with sleeps
  of 20 to 100 ms: they wait on an event now -- a probe the asker tells where it is, a watcher that hears the death
  behind the probe, a turn of the core. `AKilledAskerOnAnotherCoreIsLetGoOfAtOnce` served 3, 1, 2 under a stall of 300
  ms before the kill, and `ADownEventSentToTheProbeLetsGoOfNoLiveAsker` failed 12 runs in 16 under stops of a second
  (two reviews' measures). Five upper bounds on wall time ("at once": within 500 ms or 1 s) are gone with the sleeps,
  false on a stalled host: four are now an expectation that waits for nothing, sent behind the event that gives the
  loan back, and the one across cores rests on the order of the values. Forty-three mutants are caught, among them the
  asker's timeout put back, the deadline answered on its first lap, a kill that tells nobody or does not wait for what
  is on its way, a killed probe that watches no asker, an expectation not counted, a census that refuses nothing or
  takes a second probe for the first, a kit that announces no probe or withdraws another's, a driver that watches no
  probe, ends an expectation on any end of one or on anybody's word, or is known by its id alone, a destructor that
  answers, and the watch, the withdrawal and the give-back the older cases pin.

- **`qb::test::TestKit::run()` decides each verdict once (Huly QB-57).** Two results of a run went to whichever
  thread ran first. `run()` read `hasError()` once `start()` had returned and, on an error, ended its wait at
  once: a start that is refused before the driver is built leaves nobody else to end it. But a core that stops on
  an exception out of a handler sets `hasError()` too, and it can do so in its first passes, before the test
  thread has looked. A scenario that ran on, on its own core, was then reported not run to its end: 27 runs in 100
  on an M4 for a scenario whose first act makes another core throw. `run()` now ends the wait there only when the
  driver was never built, which its constructor records; a driver that exists ends the wait itself, at its
  destruction at the latest. An error on another core than the driver's ends nothing: the scenario runs on, to its
  end or to the watchdog, and `RunResult::engine_error` says so. The second: a watchdog that fired did not close
  the result. A scenario whose core still read an answer ahead of the stop -- it was held in a handler meanwhile --
  resumed and returned, and the run came back `timed_out` and `completed` at once. The watchdog's verdict is now
  final. Proven by `TestKit.ACoreThatStopsOnAnErrorRightAfterTheStartDoesNotEndTheRun` -- twenty kits a run, the
  scenario hearing the other core stop before it goes on -- and by
  `AScenarioThatEndsAfterTheWatchdogDecidedIsNotReportedCompleted`, whose hold ends when the engine is told to
  stop, heard on the core that answered: 10 runs in 10 red each on the kit as it was, none in 20 after.
  `AStartRefusedBeforeTheDriverIsBuiltEndsTheRunAtOnce` pins the half of the first rule that stays. Four mutants
  are caught: the old test put back, a driver that never says it was built, a refused start that ends nothing, a
  watchdog whose verdict is not final.

- **A core that throws in its first pass no longer refuses the start of a peer still at the barrier (Huly QB-57).**
  A core that fails once it runs stores a runtime marker over the start barrier's ready count, kept apart from
  every startup sentinel so that `Main::start()` does not read it as a start that was refused. The cores had no
  such care for each other: one still waiting at the barrier read the marker as a failed start and left,
  destroying every actor it had built without running a pass. Which core reached the
  barrier last decided it. A waiting core now takes the marker for what it is, a peer's error past the barrier,
  and runs: `hasError()` reports the error, and the engine is the caller's to stop, as after any exception out of
  a handler. Proven by `MainLifecycle.APeersErrorPastTheBarrierDoesNotRefuseACoreStillAtIt` -- a hundred engines
  of two cores, one that takes 5 ms longer to build its actors and throws in its first pass, one that counts the
  pass it runs: 20 runs in 20 red before, the peer running in 6 to 19 engines of the hundred (228 of 2000), and
  none red in 20 after (2000 of 2000). Found by an independent review of the test kit
  (`qb::test::TestKit::run()`): a scenario on the waiting core never started.

- **A QUIC endpoint's socket no longer asks for broadcast (Huly QB-1246).** `qb::io::udp::socket::init()` sets
  `SO_BROADCAST` on every socket it opens, and the endpoint's was one. QUIC runs between two hosts: a client endpoint
  given a broadcast address -- `255.255.255.255`, a subnet's broadcast -- sent its Initial to every host of the local
  network once the socket had asked, on Linux, Windows and macOS (seven retransmissions measured on Linux), and waited
  for its handshake timeout. macOS refuses it only when the interface the datagram would leave by cannot broadcast
  (`EADDRNOTAVAIL`, which XNU checks before `SO_BROADCAST`). `listen()` and `connect()` now turn broadcast off on the
  socket they bind (`configure_socket()`): the system refuses that first datagram at once (`EACCES`, `WSAEACCES`), and
  the client endpoint delivers that close inside its own `connect()`, as for any address it cannot reach -- on every
  platform. A server never picks a destination, it answers the address a datagram came from: its socket does not ask
  for broadcast either. Three HTTP/3 client cases of qbm-http, written on macOS against an address "the network
  refuses at once", waited for their connect timeout on Linux: on the Mac they were written on, that refusal was the
  interface of the day (`EADDRNOTAVAIL`, errno 49 in its logs).
- **`start()` and `reset_io_state()` no longer lower the dispatch flag under the read pass that is running (Huly
  QB-1278).** `_on_message`, the flag the slicing loop raises while it dispatches, is also the guard that keeps the
  loop from dispatching a component under its own `onMessage()`, what makes `clear_protocols()` retire, and what
  makes `disconnect_now()` leave its teardown to the end of the dispatch. `start()` and `reset_io_state()` of
  `async::io` and `async::input`, and `buffered_io`'s `reset_buffered_io_state()`, zeroed it. Outside a dispatch
  that write did nothing -- every exit of the slicing loop clears the flag. From a handler -- a client that re-arms
  itself for its next connection from a reply -- it lowered all three under the read pass on the stack: a
  `clear_protocols()` made afterwards destroyed the protocol whose `onMessage()` was running (the case the entry
  below had left documented), and when the handler then ran the loop -- a synchronous wait -- the component was
  dispatched again under itself, and that nested read pass ended the protocol the first one had retired:
  heap-use-after-free, on `io`, `input` and `buffered_io` alike. The five writes are gone: the flag is the read
  pass's own, set when it begins and cleared when it ends. What changes for a handler that re-arms its component:
  it is still under its dispatch until it returns -- its component is not dispatched again before that, a clear
  still retires, and a `disconnect_now()` still waits for the dispatch to end.
- **A session whose transport was extracted is no longer dispatched, nor timed out (Huly QB-1270, QB-1248).**
  `io_handler::extractSession()` moved the session's IO object out and erased the session, and left its watcher and
  its inactivity timer as they were. A session nobody else held was destroyed there, and its destructor stopped both.
  One that was still held -- a `shared_ptr` kept across a protocol upgrade -- kept watching a descriptor that was its
  new owner's: the peer's next octets dispatched it, its read of a transport it no longer had failed, and it was
  handed `event::disconnected` on a connection that went on; and at its timer's expiry it ran its timeout and
  disconnected, the server told of a session it no longer had (found by the reviews of Huly QB-1248).
  `extractSession()` now stops the session's watcher before the transport leaves, through the base's own `stop()` -- a
  `stop()` the session declares for something else is not called --, and its inactivity timer: the one the session
  names, a public type `inactivity_timer_t` naming a public base that is a `with_timeout`, or has exactly one as a
  base, which a pointer to the session converts to, stopped through that `with_timeout` --
  `using inactivity_timer_t = ...;` as a rule -- (qbm-http's HTTP/1.1 and HTTP/2 server sessions name their base
  template's, so that a `use<S>::timeout` a session type keeps of its own is not taken for it; any other member of
  that name -- a private alias, a data member, a function, a name inherited from two bases, one naming the session
  itself, a type the session only converts to, a base that is no `with_timeout` -- does not compile, but in a final
  session, where only a public type is seen), else its `use<T>::timeout` base, found by its type, else the one
  `with_timeout` a base template has, found by deduction -- two found, neither is stopped: a session that keeps
  another names its inactivity timer. Any other `with_timeout` the session keeps is left to tick; a private one is out
  of reach and stays armed. Stopped, the timer's duration is gone: `getTimeout()` reads 0, and a holder that restarts
  the session sets it again. A session that stopped its watcher itself in `on(event::extracted&&)` loses nothing: the
  second stop is a no-op; one that re-arms its timer there finds it stopped once the transport has left. Only the IO
  object leaves, as before: input the session had read and not consumed stays in its buffer.
- **A deferred callback that runs the loop no longer waits for ever for what `defer()` delivers: the loop it runs
  drains the deferred queue (Huly QB-1246).** The queue was drained by one drain at a time, and a `run()` reached from
  inside a deferred callback drained nothing. A callback that waited by pumping the loop -- `run_sync()` of an
  awaitable, `run_until()` of a flag, a module's `await()` -- therefore never saw anything delivered through `defer()`,
  which is how qb-io delivers a connect refused at once: `defer([] { run_sync(connect(refused)); })` span at full
  speed, the queue never empty (so the pump never parked) and never drained (so it never emptied). A loop run from a
  deferred callback is now a turn of its own inside that callback's: its drain runs the callbacks queued behind the
  one that pumps, and those queued meanwhile, in queue order, each once; the enclosing drain then runs only what is
  left of its own snapshot, so no callback runs twice and none queued after a drain began is run by it; one generation
  a turn holds inside the nested turn as outside; `clear()` ends every drain on the stack. Under a blocking run,
  nothing queued waits on the poll: `defer()` feeds the in-loop drain unless that drain is running a callback at that
  moment -- what is deferred under it is served by the drain's own re-arm, or by the tail of the pump it was deferred
  in (the feed was skipped whenever a drain was on the stack, any drain, so a run that only a break ends, opened from a
  deferred callback, never served what its own handlers deferred, and what a callback drained at the tail of a nested
  turn deferred waited on the poll of the blocking loop above it) --, a blocking run opened from a callback being
  drained hands the queue to that drain on entry, and the count of blocking runs on the stack is 32 bits wide (a byte
  read zero with 256 of them, and the drain stood down in the 256th).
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
  be lost at the pump's next pass and the run would never end. So the run keeps the request, and ends -- before it
  polls again -- once whatever pumped has returned to it: a deferred callback of the run, whatever it pumped with; a
  watcher's handler that pumped with the library's pumps (`async::run(flag)`, `run_once()`, `run_until()`,
  `run_for()`, `run_sync()`, `run_once_for()`) or with `EVRUN_ONCE` turns. That ends the run in orders in which the
  break was ALREADY lost: asked by a handler or a callback under any of those pumps, or before one pumped in the same
  iteration -- a watchdog timer that fires under a `run_sync()` now ends the main loop it was armed for. New
  `listener::relay_break()` is the last statement of a pump written by hand over `run(EVRUN_NOWAIT)` in a watcher's
  handler; without it the run does not end when that handler returns: the request stays kept, and is said again the
  next time the run itself drains a deferred callback or one of those pumps returns to it. A run of that kind opened
  under another is ended by its own break alone, and a break the outer one keeps outlives it. A break names no run: a
  callback queued behind one that OPENS such a run is drained by that run, and a break it asks ends that run (it ran
  after it, and ended the outer one). The request is said again only from the run that keeps it -- under a pass of
  another pump a break ends that pass and nothing else, before it polls when it is said as the pass begins -- and only
  when the loop holds no break: the loop is asked, through qev's new `ev_break_state()`
  (`ev::loop_ref::break_state()`), so `loop().break_loop(ev::ALL)`, the loop's own call, is never narrowed by it; it is
  not kept either. And a break still ends the `ev_run` it is asked in, as it always did: a pass or a park of a pump
  under the run, before it polls when it is asked as that pass begins.
  **A listener destroyed by one of its own deferred callbacks**, when that callback returns, stops the process on a
  line that says so. The drain and the `run()` under it are member functions of the destroyed object; they read its
  freed members until now. A callback that ends the process (`exit()`) is not concerned: it does not return.
  Proved by `tests/io/unit/async/listener-defer-nested.cpp`: 43 cases, 32 of them failing on the listener as
  it was (given an empty `relay_break()`, the one member the file calls that it lacked). Fifty mutants of
  `listener.h` and `coroutine/utils.h`, one at a time: 43 fail the cases, the compiler refuses one, six survive --
  three equivalent, one that costs time and nothing else (`BM_Defer_BlockingRunChain` holds it), one that leaves a
  flag nothing reads again, one a second lock on a rule `defer()` already holds.

- **A `qb::io::uri` read or parse that cannot allocate is reported as a failed read instead of terminating the process
  (Huly QB-1248).** The readers of a uri are `noexcept` -- `read_origin_form()`, `read_absolute_form()`,
  `read_authority_form()`, `origin_form()`, `absolute_form()`, `authority_form()`, the factory `uri::parse()`, the
  constructor and the assignment that take a `std::string` rvalue -- and they allocate: the copy of the text, the
  query map's buckets and nodes, a vector a key, a key or a value decoded past the small-string buffer. A
  `std::bad_alloc` out of any of them met the `noexcept` boundary and called `std::terminate()`, and so did the query
  map of the copying constructor and assignment. Each reports it now as it reports a malformed text: the in-place
  readers return `false`, and every reader leaves a default-constructed uri whose `is_valid()` is false -- `source()`,
  every component and the query map empty -- which keeps its storage for the next read. A failed read whose
  `source()` is empty, of a target that is not empty, is that failure: a malformed target keeps its text (qbm-http
  answers it `503`). The three request-target factories take a text their caller copied, a by-value parameter whose
  copy throws in the caller. The copying constructor and assignment throw `std::bad_alloc` when the text cannot be
  copied, the assigned uri as it was, and `decode()` and `encode()`, no longer `noexcept`, throw it when their result
  cannot be allocated, as a `std::string` does; `normalize_path()` returns `false` with its path as it was, a backslash
  read as a separator where it stands instead of the path rewritten first. Under MSVC's debug standard library
  (`_ITERATOR_DEBUG_LEVEL` above 0), whose `noexcept` string constructors and moves allocate a container proxy, a
  failure there still terminates. A read that can allocate runs the instructions it ran before --
  `read_origin_form()` the same 11 (Apple clang 21, Release, arm64), `parse()` its body -- the handlers lying outside
  them, and the query map takes each decoded key by move: one allocation fewer a key past the small-string buffer.
  `parse()` itself holds no handler: the query map is all a parse allocates, so that failure is caught around the one
  call that builds the map, in a function of its own that is never inlined. A function-try-block around `parse()` put
  the whole scan of the text in a try region, which MSVC 19.51 compiles with other registers and another block order:
  2 to 3 % of a parse (`BM_Uri_ParseCommon/case:0` 287 -> 281 ns, qbm-http's `BM_Uri_ParseSimple` 235 -> 228 ns), where
  g++ 14 runs the two forms within ten instructions of each other.
  `qb-io-test-unit-uri-alloc` makes every allocation of every reader fail in turn.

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
  - **`async_generator<T>`** is resumed by its loop's scheduler, as a task is, and takes `task<T>`'s pool with a task's
    rules: its frame is made and destroyed on its loop's thread (one destroyed on another goes to that thread's free
    list), it now counts in the pool's `live_frames`, and AddressSanitizer sees it reused rather than freed. One made,
    awaited once and destroyed costs 468 instructions where `malloc` cost 555 (callgrind, g++ 14 Release, glibc 2.41).
  - **`generator<T>`** is a plain value a program may move to another thread and destroy there, so it takes neither the
    pool, whose per-thread free lists kept such a frame until the destroying thread exited -- 20 000 generators made on
    one thread and destroyed on another left about 2.5 MiB more there at every round (measured) -- nor the aligned
    `::operator new`, which glibc serves off its fast path: 296 instructions a generator made, advanced once and
    destroyed, against 216 with `malloc`. Its `operator new` takes an ordinary block `frame_alignment()` bytes larger
    and places the frame at its first aligned address past the word that keeps the block's own, as MSVC's
    `_aligned_malloc` does: 218 instructions. `frame_alignment()` is the cache line, or the promise's own alignment
    when that is stricter, so a `generator<T>` of a value aligned past the cache line has its promise aligned too.
  - **Past the cache line**, the pooled promise types (`task<T>`, `async_generator<T>`) take the same realigned block,
    `CoroutineFrameAllocator::allocate_realigned`, instead of a pool block: `QB_CORO_PROMISE_POOLED_NEW_DELETE()`
    routes there when `alignof(promise_type)` exceeds `kAlign` (`if constexpr`), its three operators alike, the frame
    counted in `live_frames` as a pool block is. A `task<T>` or an `async_generator<T>` of an `alignas(128)` value had
    about half its promises off the 128-byte boundary with the pool (29 to 33 of 64 across runs of g++ 14, clang 19,
    clang-cl 22). Measured with callgrind (g++ 14 Release, glibc 2.41): a
    `task<Ev128>` made, awaited and destroyed costs 366 instructions with the realigned block, 444 with the aligned
    `::operator new`, and cost 276 with the pool block that misaligned it; at or below the line the change is
    `if constexpr`'s other branch, and a program of `task<int>`, `task<std::string>` and a 64-aligned `task<T>` builds
    to the same machine code, every function (g++ 14), and the same MSVC 19.51 listing. (MSVC compiles the three for
    such a `T` since the entry below.) What no allocator can align is a frame local aligned past its promise's
    alignment: `operator new(size)` is not told it, and GCC, clang and clang-cl give it no more than the frame's base.
  - **Witness.** `qb-io-test-unit-over-aligned-promise` keeps 64 frames of each kind alive at once, a small heap block
    between each two, and reads every promise and local address through a volatile (the residue of a typed pointer
    to an over-aligned object may be folded to 0). On the base, 46 to 50 of 64 promises and 92 to 98 of 128 local
    addresses were off the 64-byte boundary with g++ 14 and clang 19 (Release) and clang-cl 22; MSVC 19.51 aligned
    every frame, before and after. Green on all four, and so is
    `OverAlignedPromise.GeneratorOfAValueAlignedPastTheCacheLineHasAnAlignedPromise` (an `alignas(128)` value: 33 of
    64 promises off the 128-byte boundary when the frame takes the cache line only; on MSVC since the entry below).
    `GeneratorSync.AFrameMadeOnOneThreadAndDestroyedOnAnotherBelongsToNeither` holds `generator<T>` off the pool:
    neither thread's pool count moves.
  - **The coverage lane's red was this test's own probe.** Its `probe_task` promise is `alignas(64)` and had no
    `operator new` either. GitHub's Ubuntu 26.04 image installs the distribution's x86-64-v3 variant, whose gcc-14 and
    gcc-15 are configured `--with-arch-64=x86-64-v3`: AVX2 by default, which qb's Release flags pin away
    (`-march=x86-64`) and its Debug and coverage builds keep. There, the probe's promise was zero-initialised with a
    256-bit aligned store (`vmovdqa`) that faulted whenever the heap put the promise at 16 or 48 mod 64 -- which the
    opt-in codecs and the test order decided. The probe takes the pool too, and its promise's alignment is now
    asserted, with `task<Wide>`'s.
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
  The three promise types declare their default constructor now.
  - **Witness.** `GeneratorSync.NextReturnsWhatTheBodyYieldsNotAnArgument` and
    `GeneratorSync.AnExceptionPtrArgumentIsNotAStoredException` (`qb-io-test-unit-generator-sync`),
    `GeneratorAsync.AnExceptionPtrArgumentIsNotAStoredException` (`qb-io-test-unit-generator-async`),
    `CoroutineExceptionTests.AnExceptionPtrArgumentIsNotAStoredException` (`qb-io-test-unit-exception-propagation`):
    free coroutines, since a lambda's closure object comes first among its promise's arguments. Red on the base with
    g++ 14, clang 19 and clang-cl 22; green on MSVC 19.51 before and after.

- **MSVC compiles a `task<T>`, a `generator<T>` or an `async_generator<T>` of a `T` aligned past 64 (Huly QB-1246).**
  MSVC refuses a by-value parameter whose type is aligned past 64 (error C2719; measured with MSVC 19.51 on x64: 8, 16,
  32 and 64 accepted, 128 and 256 refused, for a free function and a member of a class template alike), and the three
  promise types took the operand of `co_return` and `co_yield` as one, so none of them compiled there for such a `T`.
  They still take it by value wherever a compiler accepts the parameter. Only on MSVC, for a `T` aligned past 64
  (`detail::operand_by_reference<T>`), a `T const &` overload takes an lvalue (and a const rvalue) and a `T &&` one the
  rest: an lvalue copied once and an rvalue never, a move-only `T` and a braced aggregate taken, each call as `noexcept`
  as the by-value parameter made it. The by-value `yield_value` / `return_value` is a member template whose parameter
  type is formed only when it is chosen: MSVC raises C2719 on the declaration of the parameter, even when a constraint
  removes the overload. For every other `T` and compiler what `co_return` and `co_yield` do did not change (only a
  program naming `promise_type::return_value` or `yield_value` itself sees a member template): a program of `task<int>`,
  `task<std::string>`, a 64-aligned `task<T>`, `generator<int>` and `async_generator<std::string>` builds to the same
  machine code, every function (g++ 14, -O3), and MSVC 19.51's listing differs only in manglings, label numbers, the
  header's path in a string and an unreferenced copy of the new `yielded()` helper. Taking every operand by reference
  instead was built and withdrawn: it refused a volatile scalar, a `T` whose copy constructor takes `T &` and a type
  with ref-qualified conversions to `T const &` and to `T &&`, and changed what a forwarding constructor, an explicit
  move constructor, a move-assignment that swaps, a one-element brace of a `T` with an initializer_list constructor
  (g++, clang-cl) and the `noexcept` of a call whose move can throw do. On MSVC a `T` aligned past 64, of which nothing
  compiled before, meets five of these: a non-const lvalue reaches its copy constructor rather than an unconstrained
  forwarding one; an explicit move constructor is used, a copy fewer; a move-assignment that swaps hands the previous
  value back to the operand; and a copy constructor taking `T &`, or an rvalue converting to `T` through conversion
  functions qualified by value category, does not compile; an xvalue or a const local is also moved once less. qb's
  other templates that take a `T` by value -- `shared_task<T>`, `channel<T>`, `single_generator`, `iota`, `range`,
  `repeat`, `repeat_n`, and stream.h's `single`, `repeat_value` and `timer` -- still refuse such a `T` on MSVC. arm64
  Windows is inferred from x64, not measured.
  - **Witness.** Over the by-value headers MSVC 19.51 does not compile `qb-io-test-unit-over-aligned-promise` (C2719 at
    `generator<T>::promise_type::yield_value`, `task<T>::promise_type::return_value` and
    `async_generator<T>::promise_type::yield_value`); over these it compiles and passes, its three `alignas(128)` frame
    cases no longer kept off MSVC, and six operand cases across the three promise types: an lvalue copied once and an
    rvalue never, the same lvalue yielded twice copied then move-assigned, a move-only value and a braced aggregate, and
    -- asserted per compiler -- the forwarding constructor, the explicit move constructor and the swapping
    move-assignment above, with the `noexcept` of each call asserted. `qb-io-test-unit-promise-operands` holds the
    by-value meaning: every operand shape, the eight above among them -- the brace, on which the compilers disagree,
    held to what a by-value parameter is on each -- green over both headers on g++ 14, clang 19, clang-cl 22 and MSVC
    19.51. The by-reference headers fail it: three shapes and the `noexcept` asserts refused to compile, then four
    shapes red at run time on g++ 14, three on clang 19.

- **A QUIC endpoint kept in static storage no longer writes into its thread's freed event loop at process exit:
  `close()` no longer arms its timer (Huly QB-1246).** `qb::io::async::quic::endpoint::close()` asked the backend to close, sent
  what that left to send, reported the connections it ended, then stopped its two watchers and closed the socket. A
  closed backend still has a deadline, its closing period, and the drain of its last packets armed the endpoint's timer
  for it -- for the next lines to stop: a start and a stop of one watcher in one call, which nothing showed in a
  running program. But `exit()` destroys the main thread's `listener::current`, a thread-local, before the objects with
  static storage, and an endpoint's destructor closes it. An endpoint a program keeps there -- an HTTP/3 client, a
  server -- started its timer on a loop already freed: a g++ 14 Release build ended on `free(): corrupted unsorted
  chunks`, `corrupted double-linked list` or a segmentation fault at exit, and AddressSanitizer reports a
  heap-use-after-free in `time_update`, under `event::timer::start` and `endpoint::arm_timer`. An endpoint the program
  had closed itself was hit too: its destructor closes it again. `close()` now holds its timer aside
  while the backend closes, so its drains arm nothing, and the timer is the endpoint's again when the close returns.
  A handler told there that its connection ended may close; its `connect()` is refused until the close returned (Huly
  QB-1283: it registered a timer the close released as it resumed, and the close ended what it started) -- deferred
  (`qb::io::async::defer()`, a call of its own with the caveats the API page names), it starts once the close returned
  -- and the endpoint keeps the one registration it had. Stopping a watcher after the loop was already safe, since the
  loop detaches what is left on it; starting one is not, and qb-io has no door for it (the note on `event::base`).
  - **Witness.** `qb-io-test-system-quic-endpoint-static-exit` runs an endpoint with static storage to the end of a
    child process, in four states and from two places, an `atexit` handler registered before the endpoint as its
    judge. With `close()` as it was, 4 of its 9 cases fail in a g++ 14 Release build and 5 under AddressSanitizer;
    the two cases that run in the test's own process pin what the timer held aside must not break: an endpoint that
    closed connects again on its own timer, three times over the same two registrations, and a handler that closes
    and connects again from inside the close -- refused since Huly QB-1283, after this count was taken -- leaves the
    endpoint the two registrations it had, which connect again once the close returned, and none behind it once it is
    destroyed.
  - **For the modules' tests.** `tests/io/shared/static_exit_support.h` is what the witnesses of an object with static
    storage share, qbm-http's, qbm-redis's and qbm-pgsql's included: a loopback relay the test steps by hand, the
    record of a case and the judge that reads it, the places a program ends from, and the matcher of a child whose
    stderr is its verdict and nothing else.

- **A read takes the room left under the read-buffer cap and is refused only when none is left: a cap below 64 KiB no
  longer refuses every read, and a stream that fits its cap is read whole (Huly QB-86).** `qb::io::istream::read()`
  -- the read of every stream transport -- and `transport::stcp::read()` asked for a whole bucket
  (`QB_DEFAULT_READ_BUFFER_SIZE`, 65 536 octets) and answered `ErrBufferLimitExceeded` whenever a bucket did not fit
  under `max_read_buffer_size()`. Two consequences, neither of them what a cap says. A cap below the bucket refused
  EVERY read: a stream given a cap of 1 KiB, or of 32 KiB, never read an octet, and its session was disconnected with
  `buffer_overflow` at the first one that arrived. And a stream whose buffered input came within a bucket of its cap
  was refused although the octets waiting fit: under a cap of 100 000 octets, the read that followed the 34 465th
  buffered octet was refused, so what a cap let through depended on where the reads happened to fall. A read now asks
  for the bucket or the room left, whichever is smaller, never reads past the cap, and is refused only when the
  buffer already holds the cap -- or more, a cap set under what is buffered; what a read has no room for stays where
  it was, and is read once the protocol has consumed. Unchanged: a cap of `SIZE_MAX` (-1) is no cap, a cap of 0
  refuses every read, and `transport::udp`, which keeps a datagram whole or not at all, and the QUIC stream, which
  is handed whole pieces, already refused only what does not fit. Unchanged too, and now written down: a buffer at
  its cap is refused at the next read whatever brings that read, so a peer that ends its stream then ends the
  session as an overflow (`buffer_overflow`), not as a close (`peer_closed`). A read costs no more than it did: one
  of its two comparisons selects the size where it branched (arm64, Release: 25 instructions run for a TCP read that
  fills its bucket, where 29 did).

  Over TLS a record is decrypted whole, so a read with less room than the record leaves the rest inside the TLS
  session -- which could not happen while a read took a whole bucket, larger than any record. The socket is empty by
  then and raises no event for those octets: `async::io` and `async::input` now dispatch the component again while
  its transport holds some (`transport::stcp::held_input()`, under Added), as a level-triggered loop does for octets
  still in a socket -- read when the protocol has made room, refused when it has not. Nothing waits inside the
  session for the peer's next record. That dispatch is for a started component with its protocol in place, after a
  read that took octets: a session that calls `stop()` in a handler is left alone, and `start()` and
  `ready_to_read()` ask once for what the transport holds, so a session that resumes, or the new owner of an
  extracted transport, reads it -- with its protocol in place: `start()` then `switch_protocol<P>()`, in that order,
  asks while there is no protocol to read with, and feeds nothing. `transport::stcp::read()` is one read of the
  socket now: the second read it made, of what OpenSSL still held, could not run after a read of a whole bucket and
  is gone. An ordinary TLS dispatch pays one flag for this: `read()` records whether it filled the place it asked
  for (`last_read_filled()`, under Added), and the bases ask OpenSSL what the session holds only after such a read.

  A session can set a cap of 0 now, to read nothing more. Its lingering close -- which reads and drops what the peer
  still sends until the peer closes or `linger()` elapses -- can then drain nothing: it ends at the first octet that
  arrives, where it would have been dispatched for that octet on every pass of the loop until its bound.
  - **Witness.** Thirty-one cases in six test binaries that already existed. `qb-io-test-unit-stream-templates` reads
    a scripted transport under a cap of 1 KiB, a cap of one bucket and 1000 octets filled exactly, a cap set under
    what is buffered, and under a cap of four buckets and no cap, where one read takes exactly a bucket: with the read
    as it was, the first three fail on a read refused where the cap has room for 1024 octets, for 1000 and for 7.
    `qb-io-test-system-secure-transport-loopback` does the same over a TLS connection whose two ends the test thread
    drives, record by record: of a 3000-octet record under a 1 KiB cap, 1976 octets are held inside the session with
    the socket empty, kept while the read is refused for want of room, and read in order as the buffer is flushed; two
    of those three cases fail before, and a fourth follows, read by read, what the transport records of its last read.
    `qb-io-test-system-tls-text-roundtrip` runs a session that sets its own cap, over TLS and over TCP with one
    harness -- forty lines under a 1 KiB cap, then a line the cap cannot hold; a stream of exactly the cap, then one
    octet more, or the peer's end of stream -- and one TLS record of thirty lines under a cap that holds ten, on a
    session and on a component built on `input<>`: without the dispatch for what the transport holds, ten lines are
    delivered and 1976 octets wait inside the session until the case gives up; a session that stops itself after those
    ten is delivered nothing more, and its `start()` delivers the other twenty.
    `qb-io-test-system-async-bases-framing` pins the dispatch without TLS, on components whose transport holds its
    input in memory over a socket nobody writes to: read from `start()` on and from `ready_to_read()`, not while
    stopped, not before the component has a protocol -- it stays connected, and reads once it has one -- not while a
    duplex component waits for writes alone, once only when the reads take nothing (a watchdog ends the case where
    that would otherwise never return), and, for a transport that says which of its reads filled their place, with no
    question after one that did not. `qb-io-test-system-text-protocol-roundtrip` has a lingering session with a cap of
    0 end at its peer's next octet, under a bound of 30 s. `qb-io-test-system-transport-accept-loopback` reads and
    sets the cap on both forms of the session, and has a connected session read six octets of ten under the cap of six
    it has just set. The binaries that set a session's cap did not compile before: a session had no such member.
- **`file_watcher::read_all()` returns when its input buffer holds its read cap, instead of reading for ever (Huly
  QB-86).** `read_all()` reads until a read returns nothing. A read the cap refuses returns neither nothing nor a
  failure, and `read_all()` took it for octets read: it read again, was refused again, and never returned -- the
  thread's loop stopped inside it, with every actor of that core. A watched file reached it by growing to within a
  bucket of the cap (200 MB by default) with nothing its protocol frames, and so did an `async::file` given that
  much content its protocol does not frame. It answers -1 now, as for a read that fails: the watcher stops and the
  file is closed.
  - **Witness.** `KernelEvents.ReadAllEndsWhenTheInputBufferHoldsItsCap` (`qb-io-test-system-kernel-events`) reads a
    5000-octet file with no message in it under a cap of 1 KiB: one read to the cap, one refused, -1. Before, a
    watchdog in the test's own `read()` ends the loop after 10 000 reads.
- **A TLS session saved from a connection resumes after that connection is closed (Huly QB-1270).** OpenSSL discards
  the session of an `SSL` object freed while its shutdown state says this side never ended the session, and no qb
  close has set that state since the `SSL_shutdown()` call was taken out of `ssl::socket::disconnect()`, before 2.0:
  the client's quiet-shutdown mode, kept at connect, only told that call to set it without sending. So a session taken with
  `get_session()` resumed while its connection lived, and made a full handshake -- silently -- once the socket was
  destroyed or assigned: after the client's own close and after the server's alike (measured: OpenSSL marks the saved
  session not resumable; TLS 1.3 and 1.2). Every close now records this side's end of the session
  (`SSL_SENT_SHUTDOWN`), with the `close_notify` it sends or without one, and so does a socket destroyed, assigned
  or re-`init()`ed while still connected (which writes nothing). A reset is a socket error, not a TLS one: the
  session of a connection its peer reset resumes too (measured, TLS 1.3 and 1.2). Unchanged, and OpenSSL's own rule:
  a session whose connection ended on a fatal TLS error -- a peer's EOF with no `close_notify` is one -- does not
  resume.
- **On macOS a shutdown of both directions sends this side's FIN after the peer's: `disconnect()` no longer leaves a
  peer that ended its side first waiting for the end of the stream until the socket is closed (Huly QB-1270).** XNU
  shuts a socket's receiving side first and, once it is shut -- the peer's FIN arrived, read or not --, refuses
  `shutdown(SHUT_RDWR)` with `ENOTCONN` before it shuts the sending side: no FIN left (measured on macOS 26, XNU
  12377; Linux and Windows send it). `qb::io::socket::shutdown(QB_SD_BOTH)`, and through it `tcp::socket::disconnect()`
  and `ssl::socket::disconnect()`, now shut the sending side alone where XNU refuses both, and succeed as on Linux
  and Windows. The io objects were not affected: the loop closes the descriptor of a connection they end after its peer,
  and `close()` sends the FIN. A socket driven directly was: its answer to the peer's `close_notify` reached the peer,
  and then nothing. Two cases of `qb-io-test-system-tls-close-notify` and
  `TCPSocket.AShutdownOfBothDirectionsAfterThePeersFinSendsOurs` are red without it on the macOS runner, with OpenSSL
  4.1.0 and 3.5.9 alike, and green with it. Where XNU takes the call it is still the call: a socket shut with input
  unread sends a FIN, as before (`TCPSocket.AShutdownOfBothDirectionsWithInputUnreadEndsAsTheSystemsOwn`).
- **With OpenSSL 4 a socket error a TLS receive or an application write meets ends the session: `ssl::socket::read()`
  and `write()` report an `EINTR` or `ENOBUFS` OpenSSL ended it on as `ECONNABORTED`, never as an error to try again
  (Huly QB-1270).**
  OpenSSL 4 holds to what `SSL_get_error(3)` says of `SSL_ERROR_SYSCALL` in both majors, "no further I/O operations
  should be performed on the connection": from the failing call on the session is in OpenSSL's error state, and every
  read or write fails with `SSL_ERROR_SSL`, no system call, and the system error an earlier call left (measured with
  OpenSSL 4.1.0 on macOS: a reset met by a read or a write, an `ENOBUFS` or `EINTR` write of application data, an
  `EINTR` read, a read waiting in a TLS 1.2 renegotiation). An error met by the write of a handshake message -- a
  KeyUpdate answer a write sends first, a renegotiation's ClientHello a read sends -- it lets go on, as OpenSSL 3 does
  every one of them (3.5.9 on the same machine, 3.5.7 on Linux, 3.6.3 on Windows). qb-io makes a read or a write
  again after an error it reads as "try again" -- `EINTR`, and `ENOBUFS` on a write, which OpenSSL's socket BIO
  reports as `SSL_ERROR_SYSCALL` --: with OpenSSL 4 that call failed with whatever error an earlier one left. A read
  made again directly returned -1 with the `EINTR` it was failed with, a "try again" for ever while the descriptor
  stayed readable; through the loop the io object ended with the error something else had left (`ETIMEDOUT` on the
  macOS runner). `read()` and `write()` now report the session aborted at the failing call where OpenSSL ended it --
  its error state, read through `SSL_state_string()`, never inferred from its version or from `SSL_in_init()`, which
  a handshake message in flight sets too --: `ECONNABORTED` (`WSAECONNABORTED` on Windows), which no io object makes
  the call again after: it ends the connection at once, and `on(event::disconnected&&)` carries that error; and a
  read OpenSSL refuses never reports a "try again" an earlier call left (as a write has not since 3.4). Where OpenSSL
  keeps the session nothing changes (a write in a TLS 1.2 renegotiation, which OpenSSL 3 refuses itself when it is
  made again, fails as before); a reset still reports its own error. What an application sees with OpenSSL 4: an
  `ENOBUFS` on a TLS write of application data ends the connection -- its peer reads it cut, with no `close_notify`
  -- where OpenSSL 3 lets qb-io write again; a reset ends it as before, nothing is written into it, and a session
  saved from it still resumes. OpenSSL's socket BIO takes a real `EINTR` for "try again" itself: the read cases need
  a BIO that fails a call with one. Witnesses, in `qb-io-test-system-tls-close-notify`, each stating what each major
  does: a read and a write failed once at the socket and through an io object, and a read waiting in a renegotiation,
  red with OpenSSL 4.1.0 without the change and green with it; a write failed once while a KeyUpdate is answered and
  a read whose renegotiation ClientHello fails (the session goes on with both majors); the resets met by a read and by
  a write.
- **A TLS read that must write first no longer waits for readability: a renegotiation, a client certificate asked for
  after the handshake or a server's handshake flight its socket could not take at once no longer stalls the connection,
  and an `ENOBUFS` that write meets no longer ends it (Huly QB-1270).** `SSL_read()` writes when a handshake message
  answers what it read -- a TLS 1.2 client's ClientHello answering its server's HelloRequest, a server's answer to a
  renegotiation its context allows the client (`SSL_OP_ALLOW_CLIENT_RENEGOTIATION`), a TLS 1.3 client's Certificate and
  Finished answering a CertificateRequest sent after the handshake (`SSL_set_post_handshake_auth()`) -- and a server's
  first reads write its handshake flight. When the socket could not take that write, `ssl::socket::read()` answered `0`,
  "nothing yet", and every io object waited for readability: the peer, waiting for that message, sent nothing more, and
  the connection stalled until a timeout ended it. A socket error OpenSSL lets the session go on after did no better: an
  `ENOBUFS` that write met was taken for a reset and ended the connection, as one a handshake step met in `handCheck()`
  did -- a server's flight, a client's ClientHello --; an `EINTR` a BIO failed it with was made again on readability
  alone, the same stall. `read()` now answers `-1` with a would-block and `read_wants_write()` (new, see Added) is true;
  a handshake step that meets such an error is kept -- `handshake_status()` answers `0` and `handshake_wants_write()`
  true -- and made again when the socket can take a write; a blocking `connect()`, which has no later pass to make it
  again, still fails on it. Where OpenSSL ended the session on the error (OpenSSL 4, its error state) the read still
  reports it aborted. The io objects that read -- `io<>`, `input<>`, the server sessions -- watch writability alone for
  that read, and read again when it comes: OpenSSL reads nothing before that write leaves, and readability watched
  beside it -- input queued behind the peer's message -- woke the loop on every pass (measured 200 dispatches in 200
  passes, with output queued before, output published, or an empty arm made before or during the wait alike). The other
  direction had the mirror defect: `SSL_write()` takes nothing while such a handshake waits for the peer's next message,
  and `write()` answered `0` with writability still watched on a socket that stays writable -- the loop dispatched the
  object on every pass until the peer answered (200 in 200: output queued during a renegotiation, a session's greeting
  queued before the client's Finished, an `output<>` object's write). `write_wants_read()` (new) is true after such a
  `0`; the io objects -- `output<>` included -- then watch readability alone, and the pass that follows the peer's
  message writes again. An empty write arm made before or during the wait (`ready_to_write()`, `publish()` with no
  operand) still earns its `eos`, and the read's writability earns none. Not such a write: a TLS 1.3 KeyUpdate the peer
  requests is answered by this side's next write, never by its read (OpenSSL's choice, measured with OpenSSL 3.5, 3.6
  and 4.1), and nothing waits for it. A TLS 1.2 renegotiation whose server sends data behind its HelloRequest, and one
  OpenSSL defers behind a record a full socket refused, are the next two entries.
  - **Witness.** `qb-io-test-system-tls-read-wants-write`, 39 cases: the read's write refused once by a BIO in front of
    the socket's, failed once with `ENOBUFS` or `EINTR`, its receive failed once with `ENOBUFS`, or refused for as long
    as a REALLY full socket reports no room (a peer that reads none of a fill larger than its window), through `io<>`,
    `input<>`, a server session and `output<>`, and a read reached through input the session held (a read cap below a
    record). With qb-io as it was, 33 of them red on Linux (OpenSSL 3.5.7), on Windows (3.6.3) and on macOS with 3.5.9,
    the same 33, and 32 on macOS with 4.1.0, which ends the session itself on the `ENOBUFS` a write of application data
    meets (no record is held after it); green with the change on all four. The cases that pass on the base pin what did
    not change: a KeyUpdate answered by the next write, everything queued during a renegotiation delivered, an
    `output<>` handshake flight refused once, a read that waited to write reading again while output waits, an empty
    arm's `eos`, a blocking `connect()` that fails on its ClientHello's `ENOBUFS`.
  - **Cost.** Plain TCP: nothing on its read and write passes -- callgrind counts a TCP echo round trip at 3 957
    instructions and a 64 KiB bulk round at 356 513 before and after, and no function's own count moves (g++ 14 -O3, the
    difference method, three rounds); an `io<>` stores two more flags when it is constructed. A TLS read of data costs
    nothing more either: in a cell whose client only reads -- its line written on the socket itself -- the client's
    dispatch and `ssl::socket::read()` count the same instructions, function by function. A TLS write pass with output
    queued asks OpenSSL whether a handshake is under way (`SSL_in_init()`, 9 instructions in libssl) and tests the
    held-record mark: +55 instructions an echo round trip (+0.20 %: 18 in libssl for two more calls, 37 in qb's two
    dispatches that write), +245 a 64 KiB bulk round (+0.03 %: `SSL_in_init()` 45, qb's dispatch 104, and 96 in
    `memcpy()`, which copies at other alignments -- the same calls in both builds).
  - **For the tests.** `tests/io/shared/tls_wrapping_bio.h` is a BIO in FRONT of the socket BIO an `SSL` object reads
    and writes through, never chained under it with `BIO_push()`: OpenSSL before 3.5.6 leaks a transport BIO chained
    so (openssl/openssl#30458, reproduced with 3.5.0 under LeakSanitizer). qb installs no such chain;
    `qb-io-test-system-tls-close-notify`'s `inject_once` uses the wrapper too.
- **A TLS client that answers data its server sent behind a HelloRequest no longer ends the connection (Huly QB-1270).**
  A TLS 1.2 server may send application data after its HelloRequest, before it reads the client's ClientHello, and
  OpenSSL takes such data during the renegotiation from `SSL_read()` alone. An io object that answered the first such
  record queued its answer, and its write pass called `SSL_write()` during the renegotiation, which drives the handshake
  too: with a second record behind the first, the connection ended -- no error reported to the object (reason 0, system
  error 0), its answer never delivered (measured with OpenSSL 3.5.7 on Linux, 3.6.3 on Windows, 3.5.9 and 4.1.0 on
  macOS). `io<>` and the server sessions now let their read drive a handshake under way after the first
  (`rehandshaking()`, new, see Added) and write what they queued once it completes -- no later than OpenSSL's own write
  would: it writes no application data before the handshake ends. `output<>`, which never reads, still drives the
  handshake with its write, and so does a `close_after_deliver()` drain, whose read pass is off: there the connection
  still ends when the peer's next record is application data (measured with OpenSSL 3.5.7, as before). Witness:
  `AClientAnswersDataItsServerSentBehindAHelloRequest` in `qb-io-test-system-tls-read-wants-write`, red with qb-io as it
  was, green with the change.
- **A TLS 1.2 renegotiation its server asks for while the client's socket is full no longer stalls once the socket
  drains (Huly QB-1270).** OpenSSL defers a renegotiation behind a record it holds unwritten -- a HelloRequest read
  while the socket could not take the client's last record -- and starts it at its next read or write with nothing left
  to write. The write that sent that record was the io object's last: it then waited for readability, and the server,
  waiting for the ClientHello, sent nothing more (measured with OpenSSL 3.5.7: the record and the client's answers
  delivered, the renegotiation still pending after 5 s). `io<>` and the server sessions make a read once a record
  OpenSSL held -- for a full socket, or after a socket error a write is made again after -- has left: it starts the
  renegotiation, which the read then drives (previous entry); one that finds nothing costs an `SSL_read()` whose
  `recv()` would block, and a dispatch. Witness: `ARenegotiationBehindAHalfWrittenRecordCompletes` in
  `qb-io-test-system-tls-read-wants-write`, red with qb-io as it was, green with the change.
- **An io component that was never started no longer answers, or arms, from the memory its watcher was built in: an
  `output<>` that publishes before `start()` no longer aborts a build that keeps the loop's assertions (Huly
  QB-1270).** libev leaves the descriptor and the event mask of a new watcher indeterminate until its first `set()`,
  and `input<>`, `output<>` and `io<>` read that mask as what they watch -- `is_reading()`, `is_writing()`,
  `ready_to_read()`, `ready_to_write()` -- before their first `start()` too, since `publish()` asks
  `ready_to_write()`. A component's watcher is built in a block the listener recycles per handler type, so a component
  built after one of its kind was destroyed read that one's mask: it answered `is_reading()` or `is_writing()` true for
  a watcher that watched nothing, and its `ready_to_read()` or `ready_to_write()`, finding the event watched already,
  armed nothing (measured on the three bases; an `output<>` published to and never started sent nothing). In memory
  fresh from the allocator the mask was whatever it held: an MSVC debug heap fills a block with `0xCD`, and an
  `output<>` that published before `start()` then started its watcher with a mask the loop refuses --
  `libev: ev_io_start called with illegal event mask`, an assertion, which aborted every run of
  `qb-io-test-system-tls-read-wants-write` in an MSVC Debug build. `event::io`'s constructor now sets both: no
  descriptor, no event. Witnesses in `qb-io-test-system-async-bases-framing`:
  `ANewIoWatcherIsOnNoDescriptorAndWatchesNothingWhateverItsStorageHeld` and
  `ABaseBuiltOverTheWatcherOfOneThatDiedWatchingWatchesNothing`, red with qb-io as it was (g++ 14 at `-O0`; at `-O2`
  the compiler refuses the first under `-Werror=maybe-uninitialized`, on the read of the mask), green with the change,
  and `OutputStartSendsWhatWasPublishedBeforeIt`.
- **`clear_protocols()` called while a protocol dispatches no longer destroys that protocol under its own
  `onMessage()` (Huly QB-1278).** Called from a protocol's `onMessage()`, from the handler it hands the message to (a
  WebSocket `on(message)` or `on(ping)`, an HTTP/1.1 `on(request)`), or from anything those call, it destroyed every
  protocol the component owned on the spot -- while the read loop was still inside the active one's `onMessage()`.
  The modules' protocols touch their own state after their handler returns: qbm-http's WebSocket decoder resets its
  message and frame after a data frame and writes the Pong after a Ping, its HTTP/1.1 server and client reset their
  message, qbm-redis's protocol walks its pending replies. So a handler that cleared read and wrote freed memory --
  ASan: heap-use-after-free, a write in the WebSocket `Message::reset()` and one in the decoder's control-frame path.
  qb's own framers end their `onMessage()` on the handler call: a clear from their handlers was not reached. The read loop's own comments called
  the call a supported case, while `reset_for_reconnect()` said never to call it from a handler "as it destroys the
  protocol that is running"; the two now state one rule.
  - **What changes for a user: WHEN a cleared protocol's destructor runs.** From the read loop's dispatch, `clear_protocols()` (and
    `reset_for_reconnect()`, which calls it) still detaches every protocol at once -- `protocol()` is the `NoProtocol`
    sentinel when it returns, nothing more is read for them, a protocol switched in afterwards is the active one --
    but destroys them once the read pass has returned: for `async::io` and `async::input` right after the message
    loop, before the output flush, `dispose()` and `on(event::disconnected&&)`; for `buffered_io` (QUIC streams) at
    the end of `process_input()`, before its `pending_read` / `eof` hooks. So a cleared protocol's destructor now runs
    after the rest of the handler that cleared it and of its own `onMessage()` (a WebSocket Ping whose handler
    cleared still gets its Pong), after the constructor of a protocol switched in after the clear, and after that
    protocol has parsed what the same read already buffered; its memory is held until the pass ends. It runs with the
    component's dispatch flag set, as inside the call before, so its `disconnect_now()` defers as from a handler; a
    destructor of one that ends the active protocol ends the session at its next I/O event, as a clear outside a
    dispatch does. Outside the read loop's dispatch the protocols are destroyed before the call returns, as before --
    an `onMessage()` a protocol runs itself (the HTTP/1.1 end-of-stream flush from `on(event::disconnected&&)`)
    included, unless the component holds a `protocol_pass()` across it (above). This entry first listed a second
    case, a handler that zeroed the flag with `start()` or `reset_io_state()` before clearing: those no longer
    lower the flag (the first entry of this section). `switch_protocol()`
    still destroys nothing. Every clear, at once or deferred, now ends its protocols one at a time, front to back (the
    order they were switched in; libc++'s `vector::clear()` destroyed them back to front), each out of the list
    before its destructor runs, the sentinel already active: a destructor's `switch_protocol()` installs a
    protocol that is kept and its `clear_protocols()` joins the clear under way -- at once, the destructor used to
    run inside `std::vector::clear()`, writing into the vector being cleared, and the sentinel then replaced what it
    installed. The maintainer chose this over keeping the old timing and fixing each
    shipped protocol (which left users' protocols exposed) or refusing the call from a handler.
  - **Every caller, and whether it can run inside its own object's dispatch.** qb: `io::reset_for_reconnect()`, no
    caller in qb. qbm-http: the HTTP/2 client's connect (`2/client.cpp`), which waits for the previous transport's
    `on(event::disconnected&&)` -- no; the WebSocket client's launch (`ws/ws.h`), held until its disconnected dispatch
    has returned -- no. qbm-pgsql: `install_link_()` (`pgsql.h`), from a connect attempt or an adopted transport, a
    coroutine resumed outside the connection's dispatch -- no. qbm-redis: `install_link_()` (`redis.h`), from an
    attempt or `setup_connection()` -- no. (This census first answered "no" for both modules on grounds that did not
    hold: a reply handler that had just called `disconnect()` passed `setup_connection()`'s refusal, and an attempt
    begun in a handler that then ran the loop completed under it. Both modules now install a link only once the last
    link's teardown is over -- their own entries.) qb-examples: `06-modules/ws/02-chat-client.cpp`, from an actor event
    while disconnected -- no. All keep the immediate destruction. `reset_for_reconnect()` stays forbidden from a
    handler, for its buffers: the dispatch frees the message's bytes from the `in()` it empties.
  - **Cost: one load and one branch per read pass, nothing per message.** The owner is
    `qb::io::async::detail::protocol_list` (`protocol.h`): a clear during a dispatch records how many protocols it
    retired, without allocating; the read pass tests that count once and, when it is not zero, calls out of line
    (`QB_NOINLINE`) a function that takes the component alone -- the list and the dispatch flag are template
    arguments, member pointers -- so the pass computes nothing for it and keeps its registers. Compiled against
    4401d31d, the TCP echo server's `invoke()` (its read pass with the message loop inlined) gains `ldr` + `cbnz` and
    nothing else with Apple clang 21 and with g++ 16 on arm64, `cmpq` + `jne` with Apple clang on x86-64: the same
    registers saved, the message loop instruction for instruction. Each component grows by 8 bytes. A/B on an M4
    (macOS arm64), qb 4401d31d against this change, each side with its own libraries, three byte-identical copies,
    six rounds in a seeded order, two quiet windows (each cell inside one): the `buffered_io` read loop
    (`BM_Framing_ReadFrameDrain/frames:64/payload_bytes:16`) -2.25 % (A/A spread 0.49 % / 1.68 %), the `io` read loop
    over TCP (`BM_Tcp_LoopbackEcho/batch:64`) +0.66 % -- both sides bimodal, the same 22-23 us mode and a 29-31 us one
    that five runs of 18 fall into on the old side and three on the new --, an HTTP/1.1 request through the server
    (`BM_Http1_AccessLogWarm/format:0`) -1.28 % (A/A 1.33 % / 0.58 %), and the WebSocket decoder, which runs no changed
    code (`BM_WS_DecodeMaskedText/bytes:16` -0.59 %, `BM_WS_DecodePingAutoPong/bytes:0` -0.60 %): no slowdown this
    instrument resolves.
  - **Proof.** Witnesses red on 4401d31d under ASan+UBSan, every one a heap-use-after-free: a handler that clears,
    disconnects then clears, or clears then switches, on `io` (`qb-io-test-system-async-bases-framing`), `input`
    and `buffered_io` (`qb-io-test-unit-buffered-io-session`), and a WebSocket server session clearing from
    `on(message)` -- a WRITE in `Message::reset()` -- and from `on(ping)` -- a WRITE in the control-frame path
    (`qbm-http-test-system-ws-framing-edge`, in qbm-http). Green with the fix, as are the cases that pin what did not
    change (a clear outside a dispatch, a switch from a handler) and the new ones: every exit of `process_input()`,
    a retired protocol's destructor that switches, clears, or calls `disconnect_now()` (the teardown is left to the
    event it fed, not run under the read pass), a clear outside a dispatch whose destructor switches, and
    `protocol_list` itself (`ProtocolList.*`). The WebSocket witnesses also count a framer destroyed inside the
    handler and assert the Pong, so they fail without a sanitizer. Thirteen mutants, after the unmutated tree passed:
    twelve caught (destroy at once again; retire and never destroy; leak; end every protocol, the switched-in one
    too; erase them in one call; no dispatch flag while they end; a clear that does not join; no end at the read
    loop's call site; none in `buffered_io`; the sentinel after the list; the one-call `std::vector::clear()` outside
    a dispatch; the `io` call site naming another member as its dispatch flag), and one equivalent -- ending them
    right after `onMessage()` returns, per message, is as safe, nothing of a protocol running past its `onMessage()`;
    the end of the pass is where it costs nothing per message. LeakSanitizer is not available on arm64 macOS: the
    leak mutant is caught by the tests' destruction counts, and by LeakSanitizer on its own on glibc.
    qb standalone, Release, `QB_TESTS_WERROR=ON`: 265 units, 0 warnings; 265 registered, 265 executed, 0 skipped.
    The qb-io binaries above with every qbm-http WebSocket, HTTP/1.1 and HTTP/2-client binary and the qbm-pgsql
    and qbm-redis binaries that reconnect, Release with `QB_TESTS_WERROR=ON` (114 units, 0 warnings), ASan+UBSan and
    TSan: 46 registered, 45 executed, 1 skipped (a redis Unix-socket test without a socket), 0 failures, 0 sanitizer
    reports in each.

- **A connection a standalone qb-io object ended itself no longer leaves a peer that keeps writing blocked for ever,
  and the object's last bytes are no longer reset away when it is destroyed or connects again (Huly QB-1270, after
  QB-1060).** Since 3.3 a standalone object -- every client: no server owns it -- that ended its own connection
  (`disconnect()`, a framing error, a size guard, the end of `close_after_deliver()`) shut its sending side down and
  kept the half-closed descriptor until it was destroyed or its next connection replaced it. Nothing read that socket
  any more. A peer that went on writing filled the two socket buffers -- 2 721 280 octets over a Linux loopback,
  327 680 on Windows -- and then blocked, with no error, for as long as the object lived; and the close that came at
  last, with the peer's bytes unread, was a reset, which on Windows destroys what the peer has received and not read
  yet: the object's own last bytes, an HTTP/2 GOAWAY, lost at its destruction or its reconnection. Every client built
  on `async::tcp::client` had it (qbm-http's HTTP/1.1, HTTP/2 and WebSocket clients, qbm-redis, qbm-pgsql). `dispose()`
  now gives the descriptor to the thread's loop (`detail::end_transport`, `detail::close_after_peer`,
  `qb/io/async/lingering_close.h`), which shuts the sending side down -- the peer reads everything queued, then EOF
  -- reads and drops what the peer still sends, and closes on the first of the peer's EOF, a socket error,
  `linger()` or 16 MiB dropped; the object holds nothing of the connection and is destroyed or reconnected at once.
  What is readable is read in the call, so a peer that had already closed costs no watcher and no allocation; a node
  that cannot be allocated closes at once and leaves nothing registered; a closing socket is read once more before its
  final close -- the bound, the cap, the loop cleared -- so that octets still in this side's send queue are delivered,
  not dropped by a close with input unread: all but the one the byte budget ends, which is the peer to reset.
  Proven by `qb-io-test-system-close-after-peer` (24 cases), `-loop` (6), `-tls` (4), `-alloc` (2) and
  `-posix` (7: a descriptor limit, AF_UNIX; POSIX only): the cases that witness the defect are red on the base, the
  others pin what did not change (an object destroyed while connected, an acceptor, a datagram object).
  `close-after-peer`, `-loop`, `-tls`, `-posix` and the session binary were run under epoll, io_uring, poll and
  select, their fixtures asserting the backend `QB_EV_BACKEND` asked for, and all but `-posix` with MSVC on Windows;
  the per-backend matrix of the `cmake` lane (epoll and io_uring on Linux) gains `close-after-peer`, `-loop` and
  `session-close-after-peer`.
- **A server session that ends its own connection with nothing left to write no longer resets a peer that was still
  sending (Huly QB-1270).** A
  session `disconnect()`ed with everything it had queued written was released by its server at once and its
  destructor closed the socket with the peer's bytes unread: a reset, and on Windows the peer never read the
  session's last bytes (qbm-http's HTTP/2 server sends its error GOAWAY so: a Windows client that was still sending
  read none). The session is still released at once; its descriptor now goes to the loop, as a standalone object's
  does, when nothing is left to write, the session did not already linger, no size guard ended it and its
  `linger()` is positive. Proven by `qb-io-test-system-session-close-after-peer`.
- **A disposed server session that something still holds is no longer dispatched on every loop pass (Huly QB-1270).**
  `server.session(id)` is a `shared_ptr`: a session kept after its dispose had a started watcher on a descriptor that
  stayed readable, and the loop called the dead session on every pass until it was let go (200 dispatches in 200 idle
  passes). `io<>`, `input<>` and `output<>` stop a session's watcher in `dispose()`, whoever ended the connection.
- **A TLS socket that gives its descriptor away detaches its `SSL` object from it (Huly QB-1270).**
  `ssl::socket::release_handle()` (new, see Added) frees the socket BIO -- the descriptor stays open -- and clears the
  connected state before the inherited release. The inherited one left a healthy `SSL` object bound to a number the
  socket no longer owned: once that number was closed and handed out again, a `write()` on the socket completed the
  handshake it already had and wrote a TLS record of the ended connection into the unrelated connection that now had
  the number (measured on Linux and Windows: 27 octets). Proven by `qb-io-test-system-close-after-peer-tls`.
- **An io object that disconnects after its thread's loop is gone no longer writes into the freed loop, and the
  connection it ends is closed in the call (Huly QB-1246 with QB-1270).** `disconnect()` asks for its teardown by
  feeding an event to the object's watcher; fed after the thread's `listener::current` was destroyed, the event was
  queued on the loop that listener had freed -- a write into freed memory, silent in a release build. The destructor
  of a module's client calls `disconnect()` (qbm-http's HTTP/1.1 and HTTP/2 clients, qbm-redis's node pool), so a
  client with static storage did it at every process exit. The event is now dropped there
  (`detail::feed_own_watcher`, `listener.h`); `disconnect_now()` still completes the teardown in the call, and the
  connection it ends is closed in the call -- the FIN, what is readable read, the descriptor closed -- instead of
  being handed to the loop (`detail::close_after_peer`), where registering its watcher is a request the listener
  stops the process for. Starting or restarting a watcher after the loop stays outside the contract (`event::base`'s
  note). Proven by `qb-io-test-system-close-after-peer-teardown` (4 cases), which also pins where the close after
  the peer meets the listener's own teardown: a connection a coroutine frame ends while its thread's listener is
  destroyed is closed by that teardown (the second pass of `~listener`), a close handed over on a thread whose loop
  was never built builds it, and `clear()` closes as many closing sockets as a loop may hold. Mutants, the unmutated
  tree green before and after: no early return in `close_after_peer()` (the child stops on the named line, in a
  release and in a sanitized build), the event fed after the loop (heap-use-after-free under AddressSanitizer; a
  release build is silent, so the sanitize lane is the witness), one pass in `~listener` (the descriptor stays open;
  LeakSanitizer reports the node), a closing socket that does not close its descriptor (three cases).
- **A loop that has held an `ev_periodic` no longer polls and runs on every non-blocking pass under
  `QB_EV_USE_TIMERFD=ON`, and a periodic sees a step of the wall clock under non-blocking passes in every build (Huly
  QB-1277).** The first `ev_periodic` a loop starts creates the loop's realtime timerfd -- the descriptor that turns
  readable when the wall clock is set -- and it lives as long as the loop. The loop counted it in `ev_io_count`, which
  the gate of a non-blocking `listener::run()` reads to decide on a poll (`listener::_nowait_gate`), so from that
  periodic on, stopped or not, every `run(EVRUN_NOWAIT)` polled the backend and ran `ev_run`: the pass without the loop
  of QB-190 was lost on every core whose loop had held a periodic, in a program built with the option, while every
  timer still fired on time. qev now keeps that timerfd out of the count, as it keeps its wake pipe and io_uring's
  deadline timerfd (qev's CHANGELOG). Excluded alone, it would have taken with it what it was there for under a driver
  that never blocks: the loop learns
  of a step of the wall clock by reading that clock again half a second after its last read, on a pass, and the gate
  ran the loop only for the periodic's own deadline -- so a periodic due in an hour, the clock set a day ahead, fired an
  hour later rather than at once, as it already did in every build without the option. `ev_timer_next` now names that
  read while a periodic is active, and the gate runs the loop for it as for any deadline: once per half second, with no
  poll. Instructions per non-blocking pass (callgrind, the difference over 100 000 passes, g++ 14 Release, WSL2, base
  -> fix): a far timer 113.0 -> 113.0 with the option off and on; a far periodic 117.0 -> 120.0 off and 408.5 -> 120.0
  on, where the base's backend syscall on every pass comes on top, uncounted; a periodic stopped beside a far timer
  408.1 -> 113.0 on; a quiet socket polled on every pass 408.6 -> 408.2 off, 408.4 -> 408.5 on. Proven by
  `ListenerTimerGate.ThePeriodicsTimerfdIsNotAnFdTheGatePolls`,
  `ListenerTimerGate.APeriodicLetsTheLoopReadTheWallClockEveryHalfSecond` and `ListenerTimerGate.AFarPeriodicCostsNoLoopPass`
  (`qb-io-test-unit-listener-timer-gate`): with the option on, 8 of the binary's 14 cases red on the base (the three,
  and five that a periodic case run before them in the same process left red), the second red without it. The
  `cmake` lane gains a row that builds and tests qb with `QB_EV_USE_TIMERFD=ON`, `ubuntu-gcc-cxx20-release-timerfd`,
  and a step that asserts on every row that the generated loop header carries what the row asked for.

- **On Linux a loop that has run a path watcher no longer polls and runs on every non-blocking pass once the last one
  stopped, and the linux aio backend no longer makes every non-blocking pass poll (Huly QB-1277).** The first `ev_stat`
  of a loop -- every `file_watcher`, `directory_watcher` and `use<T>::file` -- creates the loop's inotify fd, which
  lives as long as the loop, and its watcher counted in `ev_io_count` from then on: once a core had watched a path and
  stopped, every `run(EVRUN_NOWAIT)` holding anything else -- a far timer, a pending `sleep` -- polled the backend and
  ran `ev_run`, in the default build (inotify is compiled in wherever the system has it). qev now stops that watcher
  with the last watch and starts it again with the next; it still counts while a path is watched, a change of a file on
  a local filesystem reaching the loop through that fd alone. The linux aio backend (`QB_EV_USE_LINUXAIO=ON`, opt-in,
  then `QB_EV_BACKEND=linuxaio`) watched its own epoll set through an `ev_io` that counted the same way from the loop's
  creation on; it is the loop's own now, as io_uring's deadline timerfd has been since QB-81. Instructions per
  non-blocking pass (callgrind, as in the entry above, base -> fix): a path watcher started then stopped beside a far
  timer 407.7 -> 113.0 with the timerfd off and 408.0 -> 113.0 on, plus the base's uncounted `epoll_wait`; a path still
  watched 408.4 -> 408.0 off and 408.4 -> 408.3 on. Proven by `ListenerTimerGate.AStoppedPathWatcherLeavesNoFdTheGatePolls`
  (`qb-io-test-unit-listener-timer-gate`), red on the base in every build (`ev_io_count` 1 after the stop, a thousand
  passes beside a far timer 1000 loop runs; under linux aio the count is 2), and by the whole binary under
  `QB_EV_BACKEND=linuxaio` with the backend compiled in: 9 of its 15 cases red on the base, 15/15 on the fix.

- **`CircuitBreaker::allow` counts a reading older than the one its cooldown runs from as no time elapsed (Huly
  QB-1237).** `allow(now_ns)` tested the cooldown as `now_ns - opened_at >= cooldown` on unsigned nanoseconds. A reading
  older than the one the cooldown runs from -- one clock, read in another order: a reading kept from before an
  `ask_guarded` whose timeout then opened the breaker, or from before a failed trial -- wrapped to ~1.8e19 ns, and the
  breaker admitted a half-open trial at once, in the middle of its cooldown. The elapsed time now saturates at zero
  (`(std::max) (now_ns, opened_at)` less `opened_at`): such a reading is no time elapsed, the breaker stays open, and
  its trial comes a cooldown after the reading the cooldown runs from, whatever stamped it (the failure that opened it,
  a trial's admission, a failed trial, a failure recorded while open, the release of an abandoned trial). A zero
  cooldown still admits at once, whatever the reading. `ask_guarded` never hands a breaker an older reading -- it reads
  the monotonic clock at the call since QB-1199 -- but code that drives a breaker by hand could. **A breaker driven by
  hand on the time of day and also asked through `ask_guarded` refuses every guarded call while its cooldown runs from a
  time-of-day stamp**: a cooldown stamped on `ctx.time()` (`ask_guarded`'s own clock until QB-1199) is decades ahead of
  the monotonic readings `ask_guarded` passes, which count as no time elapsed, where they wrapped and skipped the
  cooldown before; stamp it with `qb::mono_now()`'s nanoseconds (the QB-1199 entry under Changed); a breaker that
  already took a date keeps it since QB-1264 and must be replaced. Proven by
  `CircuitBreaker.AReadingOlderThanTheCooldownsStartCountsAsNoTimeElapsed` and
  `CircuitBreaker.AnOlderReadingIsZeroElapsedAtEveryEdge` (`qb-core-test-unit-circuit-breaker`), both red on the base,
  and by twelve mutants, all caught: seven of the saturation's shape (the unsigned base, both boundaries, an older
  reading refused even under a zero cooldown, one nanosecond high, `min`, a signed difference), caught by those two, and
  five of `ask_guarded`'s clock (each of its three readings on the time of day, all three, the pass's sample), caught by
  the clock cases of `ActorAskGuarded` -- among them the new
  `ActorAskGuarded.AGuardedAskReadsTheClockAtTheCallNotThePassSample` -- and of `DelayClock`. A step of the time of day
  back no longer ends a cooldown measured on it at once -- it holds the breaker open for the whole step -- so QB-1199's
  `DelayClock.ATimeOfDayStepBackNeitherCutsNorStretchesABreakersCooldown` now also requires a call two cooldowns later
  to be admitted. With Apple clang on arm64 the closed and half-open paths of `allow()` compile to the same
  instructions; the open path's `sub` becomes `subs` + `csel`, branchless.
- **A `CircuitBreaker` stamp older than the cooldown's start keeps the breaker's clock (Huly QB-1264).** `on_failure` --
  an opening, a failure recorded while open, a failed trial -- and both forms of `on_abandoned` stamped the cooldown's
  start with the reading they were given. One older than the current start -- the same clock read in another order --
  moved the start back and ended the cooldown early: a breaker opened at 1000 s with a 10 s cooldown, then handed the
  late failure of a call admitted while closed, stamped 990 s, admitted its trial at 1000 s; a late success followed by
  a late failure older than the previous start did the same. Each of the three writes now keeps the later of the two,
  `(std::max) (opened_at, now_ns)`: a stale stamp leaves the cooldown running from its start, a newer one re-arms it as
  before. And `allow()` records a trial's admission as the cooldown's start: a verdict or a release stamped before the
  admission re-arms the cooldown from the admission, where 3.3.0 re-armed it from the stamp -- so the next trial came
  sooner than a cooldown after the admission, at once when the stamp was a cooldown or more older than it (the ticket's
  sequence B: opened at 1000 s, a trial admitted at 1010 s and given back stamped 995 s, a new trial at once; now at
  1020 s). **The start never moves back for the breaker's whole life, `on_success` included: a reading ahead of the
  clock -- a time-of-day reading passed by hand to a verdict, a release or an `allow()` that admits a trial, a sentinel
  -- now holds every later opening until the clock reaches it**, where the next opening on the right clock replaced it
  before; such a breaker must be replaced (QB-1237's mixed-clock case becomes permanent). `ask_guarded` changes nothing:
  its stamps are never older than the cooldown's start (a failure and a cancellation read the clock at the call, the
  release from its destructor stamps the trial's admission, the start already). Proven by
  `CircuitBreaker.AFailureStampedBeforeTheCooldownsStartKeepsIt` (a failure while open, a failed trial, an opening from
  closed after a late success), `CircuitBreaker.ATrialGivenBackWithAnOlderStampKeepsTheCooldownsStart` (both releases)
  and `CircuitBreaker.AVerdictStampedBeforeItsTrialsAdmissionReArmsFromTheAdmission` (a release and a failure stamped
  995 s and 1005 s, an opening from closed after a success, a release stamped with the admission), red on the base at
  each of the four writes, each with its positive control (a newer stamp still re-arms the cooldown); by
  `CircuitBreaker.AnAdmittingReadingAheadOfTheClockHoldsTheStart`, the consequence above; by
  `ActorAskGuarded.AKilledHalfOpenTrialReArmsTheCooldownOnTheBreakersClock`, which now also requires the cancellation's
  release to be stamped at the kill, not with the admission; and by ten mutants, all caught: each of the three verdict
  writes stamping any reading (alone, and all three), each keeping the older stamp (`min`), the max skipped on an
  opening from closed, the admission not recorded, and `ask_guarded`'s cancellation releasing with the admission. With
  Apple clang each of the three verdict writes gains a branchless max (`csel` on arm64, `cmova` on x86-64) and the
  admission a store; the closed path of `allow()`, and `on_success()`, compile to the same instructions.
- **A wait of `qb::duration::max()` no longer ends at once, and no park of a core lasts more than a second (Huly
  QB-1227).** TestKit's watchdog was `std::condition_variable::wait_for(watchdog)`, and libc++'s `wait_for` of
  `nanoseconds::max()` returns `false` at once (its end overflows into the past; measured, while a span of 200 years
  waits): a run given no watchdog reported `timed_out` before its scenario ran. Such a watchdog now waits without end,
  on every platform (the QB-1227 entry under Changed), and a run whose engine stops before its scenario ends -- the
  scenario stopping it, another actor's exception on the driver's core, an engine that refuses to start, the driver
  built or not -- returns then, its scenario reported as not run to its end: the scenario's frame dies with its core and
  no catch block of it runs, so the driver's destructor ends the wait, and a refused start ends it in `run()` itself
  (`finish()` is first-call-wins: a driver destroyed before its scenario ends reports it not run to its end even if the
  frame finishes later), where such a run waited out its watchdog, and with none would have waited for ever. A core's
  park overflowed the same way: given `setLatency(qb::duration::max())` it returned from every park at once and polled
  -- 28 million passes a second on the M4 -- and given a latency over a second it held a `qb::Main::stop()` for the
  whole of it (19.7 s at a 20 s latency, measured), as `stop()` only advances counters, to stay safe in a signal
  handler, and wakes no parked core. One park now lasts a second at most (`qb::detail::kLongestPark`), on the condition
  variable and in the io loop alike: a stop lands within a second whatever the latency, and a latency of a second or
  less parks as before. libev already bounded the loop park at 0.743 s, except where it watches for time jumps with a
  timerfd (Linux, `QB_EV_USE_TIMERFD`): there it blocked up to the latency. Proven by
  `DelayClock.ATestKitWatchdogOfDurationMaxWaitsForTheScenario`, `MonotonicWait.ADurationMaxTimeoutWaitsUntilNotified`
  and four runs given no watchdog -- `DelayClock.ATestKitRunOfNoWatchdogEndsWhenItsScenarioStopsTheEngineAndSuspends`,
  `...WhenAnotherActorsExceptionStopsTheEngine`, `...WhenTheEngineFailsToStart` and `...WhenItsDriverIsNeverBuilt` --
  all four hung on the base, the binary ended by its own 20 s watchdog; by
  `MailboxParkHandshake.AParkLastsASecondAtMostWhateverTheLatency` and
  `...AParkOfTheLongestLatencyLastsASecondInsteadOfReturningAtOnce` (20 s and no time at all on the base),
  `CoreParkPolicy.ACoreGivenTheLongestLatencyParksASecondAtATime` (5 passes in 2.5 s, 70 million on the base) and
  `CoreParkPolicy.ACoreParkedOnItsMailboxSeesAStopWithinASecondWhateverItsLatency`, red on the base, with
  `MailboxParkHandshake.ALoopParkLastsASecondAtMostWhateverTheLatency` and
  `CoreParkPolicy.ACoreParkedInItsLoopSeesAStopWithinASecondWhateverItsLatency` for the loop park and
  `MailboxParkHandshake.AParkUnderASecondLastsItsLatency` and
  `CoreParkPolicy.ALatencyUnderASecondStillParksItsWholeLatency` as the positive controls. A one-second park would have
  hidden a park the deadline does not bound in two tests: their bounds are tightened,
  `AskDeadlines.AParkingCoreWakesForTheDeadline_*` to 500 ms and `DelayClock.ACoreParksWhileAnActorIsActivating` to 800
  ms. Nineteen mutants after a green unmutated control, sixteen caught: the condition variable's ceiling removed (the
  base), a ceiling a thousand times too short or ten times too long, the ceiling used as a floor, a past-range park
  without end; the driver's destructor ending no wait, `finish()` letting the last call win, the destructor reporting
  the scenario run to its end, `run()` ignoring a refused start, and both at once (the base); six of seven of the lot's
  earlier mutants of the helper. Three survive: the loop park's ceiling removed -- libev ends one poll at 0.743 s on
  every default build, so only a Linux build with `QB_EV_USE_TIMERFD` can see it --, a non-positive timeout reaching
  `now + timeout` (equivalent but at the range's lower end), and an ignored error of the relative wait, which a valid
  condition variable and mutex cannot provoke. The parks' cost is level -- qb-vs-others' `parked-cadence` probe, 8+8
  interleaved runs per cell on the M4, each side linked against its own qb, marker held: a mean park of 130.2 against
  130.0 us on the condition variable at 100 us, 1213.6 against 1213.1 us at 1 ms, 118.3 against 118.2 us in the loop at
  100 us, 1201.6 against 1201.1 us at 1 ms.
- **`qb::io::log::init()` can replace the logger while other threads log (Huly QB-1207).** `nanolog::initialize()`
  destroyed the logger it replaced -- its writer thread, its queue and the queue's buffers -- and only then published
  the new one. A thread that had read the old logger and was still inside its log statement pushed into the freed
  queue (AddressSanitizer: a heap-use-after-free in `nanolog::Buffer::push`, the thread held there by the test hook;
  UndefinedBehaviorSanitizer: a call through the destroyed logger's queue pointer, with a producer logging during
  repeated replacements); two threads calling `init` at once reset one `std::unique_ptr` from both; and because the
  old logger stayed published while it drained, every thread kept pushing into it, so `init` did not return while a
  thread logged faster than the writer wrote -- one call took 2.2 s, returning only when its producer stopped.
  `initialize()` now runs under a lock, publishes the new logger first, and then stops the old one: it drains what it
  already holds -- every record up to the first one a thread is still writing -- and closes its file before `init`
  returns, as before (given another path than the new one's). A replaced logger is never freed -- a thread can be
  preempted inside a log statement for as long as it likes, and the path every log call takes pays nothing to say so
  -- but kept with its queue (a guaranteed logger's 8 MiB buffer, touched where it was written, and its 128 KiB of
  write flags) and taken back by a later `initialize()` for the same queue, the one stopped longest ago first: a
  process holds at most two loggers per queue it asked for (the default logger and one `init` hold exactly two). The
  records a replaced logger still held when it stopped -- the late one and those after it -- are written by that later
  call, into its file, and lost if none comes. `nanolog::log_file_opened()` answers, on a thread that called
  `initialize()`, for that thread's last call, so two `init` calls racing each other no longer report each other's
  open. At exit the published logger is stopped and drained instead of destroyed -- unless another thread holds
  nanolog's lock then, inside `init` or `log_file_opened()`, which leaves it running; with qb-io's statics in a
  Windows DLL (qb-io built as one, or linked into one) nothing is drained, its writer thread gone by then, as before
  -- so a static destructor that logs after it no longer writes into a destroyed logger; its line is dropped (a thread
  that keeps logging faster than the writer still holds `exit` in that drain, as before). Two writer threads can now
  format at once -- the replaced logger's last drain beside the new one -- so the timestamp is broken down by
  `qb::safe_gmtime()` instead of `std::gmtime()`, whose result is one static object on glibc. The log call itself --
  `NanoLog::operator==`, `NanoLogger::add()`, the queues' `push()` -- compiles to the same instructions. Witnessed in
  `qb-io-test-unit-guaranteed-logger-buffer`: a thread held inside the replaced logger, a line logged while the
  replaced logger drains (it went to the replaced logger, now to the new one), replacements from two threads under a
  producer (every line written exactly once), a logger taken back reporting whether its new file opened, the logger
  stopped longest ago taken back first, `log_file_opened()` answering for the calling thread (and on another thread
  for the published logger, racing no `initialize()`), and a process exit after which a static destructor logs (a
  "threadsafe" death test, which holds the writer until the exit drain and counts every line logged before `exit`).
- **A child of `fork()` no longer joins, at its `exit()` or in its `qb::io::log::init()`, a writer thread only its
  parent has (Huly QB-1246).** `fork()` copies the calling thread only: the logger a child inherits is published with
  a writer thread that runs in the parent. At the child's `exit()` -- and in a child's `qb::io::log::init()`, which
  stops the logger it replaces -- nanolog stopped that logger as the parent does, by joining its writer. A join of a
  thread the process does not have is undefined: libc++ on macOS refuses it, and the child died of `std::terminate`
  (`thread::join failed: No such process`, signal 6, measured on the 3.4 train); other C libraries return from it or
  wait. A pthread_atfork handler now counts, in each child, one more fork generation -- it only increments an integer
  and takes no lock -- and a logger records the generation its writer thread started in. Stopping a logger of an older
  generation forgets that thread instead of joining it and leaves the queue and the file writer as copied, so the
  child neither drains its parent's records nor flushes its parent's buffered bytes into the file they share;
  `initialize()` never takes such a logger back, and `log_file_opened()` answers false for it -- a call the child's
  thread made in the parent does not count. A child that calls `init()` gets a logger of its own, drained at its exit
  -- and should, before it logs: a line logged into the inherited logger is never written, stays in memory, and can
  block for ever when the fork caught the parent's writer, or another of its logging threads, inside the queue's lock;
  `init()` and `log_file_opened()` wait for ever when the fork caught another of the parent's threads inside `init` or
  `log_file_opened()`. A child of `vfork()` must `_exit()`, as POSIX says. The parent is unchanged: `init()` still
  drains the old writer before it returns (Huly QB-1206). Stopping a logger and choosing one to take back read the
  generation, a relaxed load; the log call itself is untouched. Witnessed in
  `qb-io-test-unit-guaranteed-logger-buffer` by a "fast" death test (fork, no exec) whose child destroys a logger
  built directly, logs and exits, and fails with 4 wherever it stops a logger of its parent, on every C library; and
  in `qb-io-test-system-logger-fork-exit` -- a child that exits, one that logs and then exits, and one that calls
  `init()` three times, each killed after 10 s if it hangs -- with the parent's file holding each of its lines once
  and none of the child's.
- **A child of `fork()` loses nothing its parent's logger thread held, which LeakSanitizer reported at the child's
  exit (Huly QB-1246, reopened).** `fork()` copies the calling thread only, and the parent's writer thread held two
  allocations alone: the state `std::thread` allocates for the function it runs, which the running thread owns (in a
  child LeakSanitizer reached it only through its own record of that thread's start argument, until the first thread
  the child started took the parent writer's handle and replaced the record), and the heap buffer of the record it
  last wrote when the record outgrew its own buffer, held by a local of the writer's loop. In a child neither had an
  owner: LeakSanitizer reported the thread state (32 bytes with libstdc++) in a child that calls
  `qb::io::log::init()`, the record's buffer in any child forked after a long line, and the child exited 1. The
  writer thread now owns no memory: on POSIX nanolog starts it with `pthread_create`, the logger itself as its
  argument, and the record it writes is a member of the logger, which a child keeps reachable; Windows, which has no
  `fork()`, keeps `std::thread`. A child that stops its parent's logger forgets the thread by clearing a flag, where
  a fresh `std::thread` was constructed over the copied one. The parent sees no change: the writer's start and join
  throw `std::system_error` on failure as `std::thread` did, a start over a writer never joined and an exception out
  of the writer still end the program, and a stopped logger keeps no record's buffer, as the writer's own line did
  not outlive it. Witnessed in `qb-io-test-system-logger-fork-exit` under LeakSanitizer, whose parent now forks
  right after a line longer than a record's own buffer: its three cases red on the base (the long record's 512 bytes
  in every child, the thread state's 32 bytes in the child that calls `init()`) and green after, with clang 19 and
  g++ 14. The writer back on `std::thread` makes the third case red, its record back on the writer's stack all
  three, and QB-1246's own mutant -- every logger owned here -- still fails both QB-1246 witnesses.
- **`qb-core-test-system-actor-arena-poison` passes on clang 19 and still fails when the arena does not poison a
  reaped actor (Huly QB-1246).** Its watcher read the reaped actor through the dangling pointer by a member call,
  `g_doomed->payload()`. Under UBSan's `vptr` check a member call or a member access on a polymorphic class first
  reads the object's vptr outside AddressSanitizer -- clang marks that load `!nosanitize` -- finds one that names no
  `Doomed` any more (the destructors reset it, the arena's free-list link overwrites it) and reports it, and
  `-fno-sanitize-recover` ended the process on that report instead of the use-after-poison the test expects. clang
  19's `-fsanitize=undefined` includes `vptr`, so qb's own `sanitize` preset was red with Debian's default clang;
  clang 22's no longer does (read from its driver's expansion and the member call's IR), and g++ 14's checks its
  vptr load with AddressSanitizer first, so the lane and g++ were green. The read now goes through a pointer to the
  data member, `g_doomed->*Doomed::payload_member()`: the same dangling actor pointer and the same load, with no
  dynamic-type check under any of the three (clang 22 read in its IR), so only the poisoning can report it. Measured
  on clang 19 and g++ 14: green 3 of 3; with the poisoning removed from `thread_arena::deallocate`, red 3 of 3
  ("failed to die") -- while the member call, poisoning removed, still died of UBSan's invalid vptr on both, so
  accepting that message would have let the test pass with no poisoning at all.
- **A task driven by hand and kept across `reset_coro_scheduler()` is destroyed once, by its task (Huly QB-1220).**
  `destroy_all_suspended()` -- which `listener::reset_coro_scheduler()`, `recycle_coro_scheduler()` and so every
  `VirtualCore` teardown run -- destroyed every frame registered as suspended, the spawned ones and the ones a `task`
  resumed by hand owns alike. A hand-driven `task` parked on a `sleep()`, a socket wait or a channel's `recv_for()` /
  `send_for()` and kept across the reset then destroyed its frame a second time when it went; and the awaiter in it,
  which cached the scheduler it registered with, reached that destroyed scheduler at its destruction and at its
  watcher's firing (AddressSanitizer: a heap-use-after-free in `CoroutineScheduler::forget()`, from `~timer_awaiter`,
  `~timed_recv_awaiter` and `~timed_send_awaiter`; the coroutine frame pool hides the double destruction itself, which
  the frame count shows). The scheduler now destroys only what it owns -- a spawned root and its chain -- and drops a
  frame it does not own from its bookkeeping, unreported, for its task to destroy. Each thread keeps the schedulers
  alive on it (entered by the constructor, left by the destructor, trivially destructible so a thread's last teardown
  still finds it); `awaiter_base` and the channels' timed waits, when their wait ends and in their destructor, reach
  the scheduler they registered with while it lives, current or not, and the CURRENT one otherwise
  (`unregister_suspended_from()` and `forget_frame_from()`, new, through `registration_scheduler()`): the cached
  pointer is compared, never followed once its scheduler is gone. While a scheduler destroys its frames
  (`destroy_all_suspended()`, its teardown's drain) it is the thread's `detail::destroying_scheduler()`, which
  `forget_frame_if_current()` (from `~task`) scrubs too; an awaiter whose watcher fires with no scheduler current
  binds the loop's (`schedule_via_current()`) instead of the one it cached. So a wait still parked on its watcher when
  the reset runs wakes later, in the next scheduler, and so does a socket wait whose watcher had already fired, that
  watcher staying armed; a wait whose wake had already queued the frame in the scheduler the reset destroyed or
  recycled -- a timer, a channel's watchdog or hand-off, a mutex or semaphore grant, an async completion -- is not
  resumed. `reset_coro_scheduler()` now unbinds the thread's current scheduler only when it is its own -- a temporary
  listener that never created one left the thread with none -- and a scheduler destroyed while it is the current one
  unbinds itself, where it left the thread's current pointer dangling. A temporary listener that does create its
  scheduler takes over as current and leaves none bound, as before; an `Actor` now re-resolves its cached scheduler
  whenever none is bound, through `CoroutineScheduler::current()`, which binds the loop's, instead of keeping one a
  reset may have destroyed -- and since that binds a scheduler on any thread, its debug cross-thread guard now checks
  that the calling thread runs the actor's `VirtualCore`. On a thread that pumps its loop the current scheduler is the
  one a frame registered with: the waits' slow paths read it from a thread-local where they followed a member
  (`on_event_ready()`, `await_resume()`, the destructors, the watchdogs) and scan the thread's live schedulers, a
  handful, only when it is not; a scheduler's construction and destruction scan them too, and the teardown's drain
  reads one more thread-local. A parked timed wait pays more than that read: its wake resumes through
  `schedule_via_current()` (out of line on g++ 14, where the cached scheduler's `schedule_resume()` was inlined into
  the waker), and its awaiter's teardown asks `registration_scheduler()` first. Measured on an i9-12900K against the
  code before it (Huly QB-1143, `qb-io-bench-channel-timed`, 3 physical copies a side, seeded order): 50 to 58
  instructions more a parked timed message on g++ 14 (callgrind: `TimedOpsWonEarly/64` 1 094 -> 1 145,
  `SendForAfterRecvForHistory/0` 2 011 -> 2 069), +0.5 to +1.9 % in time where two alignment families read it on
  one side (+2.75 % in one family on one cell), level on MSVC 19.51 in three layouts; the paths that park on no timer
  cost nothing, a try-send and try-receive executing the same 47.9 instructions a message and an untimed parked
  hand-off 260.1 against 260.0.
  The table holds 16 schedulers per thread:
  beyond that, an awaiter falls back on the current one, and a frame registered with one of the rest that is not
  current stays in its sets; and it is the thread's own, so a scheduler must die on the thread that built it. A handle
  `detach()`ed from its task and dropped is leaked by whoever dropped it, as with no reset. Witnessed in
  `qb-io-test-unit-scheduler-lifecycle` for `sleep()`, `recv_for()`, `send_for()` and a socket wait -- each destroyed
  once by its task, each woken in the next scheduler or with none bound -- for `recycle_coro_scheduler()`, for a
  scheduler destroying its frames while another is current, whether they registered with it or with the current one, for
  a frame registered with a live scheduler that is not current, for the live-scheduler table, for a temporary listener's
  reset, with and without a scheduler of its own, and for a scheduler destroyed while current; and in
  `qb-io-test-unit-scheduler-abandoned-frames` for its teardown; and in `qb-core-test-system-coroutine-basics` for an
  actor that spawns after a reset on its core, and with its core's scheduler alive but unbound.
- **A `task` destroyed unfinished leaves the queue of every scheduler of its thread, not only the current one's (Huly
  QB-1245).** `~task`, and a move-assignment over an unfinished task, scrubbed the frame from the current scheduler --
  and, since QB-1220, from the one destroying its frames -- before freeing it. A waker queues a frame in whichever
  scheduler is current when it fires: a channel's or a mutex's hand-off, an event's `set()`, a timer whose watcher fired
  under another scheduler. So a task destroyed while another scheduler was current, or none -- the window a temporary
  listener that created its own scheduler leaves behind -- left the entry in a live scheduler, whose next `run_ready()`
  or teardown drain read the freed frame (`done()`, then a resume; the coroutine frame pool hides it from
  AddressSanitizer). `forget_frame_if_current()` now scrubs the current scheduler, every other live one of the thread
  (QB-1220's table of 16) and one destroying its frames beyond that table; with one scheduler per thread -- a
  `VirtualCore`'s -- it costs one more thread-local read, on the path of a frame destroyed unfinished only (`when_any`'s
  losers, cancellations). A spawned root its scheduler destroys -- `destroy_all_suspended()`, `cancel_spawned()`, the
  reclaim of every helper -- never goes through `~task`, and only its own scheduler's queues were scrubbed: both now
  scrub it from every other scheduler of the thread that may hold it, as `~task` does -- every live one of the table,
  and the current one and the one destroying its frames beyond it -- in one pass over the table: three thread-local
  reads per reclaimed frame, a `when_any` loser's or a timeout's, cancellable operation's or deadline's reclaim, and
  with one scheduler per thread nothing more. Both scrubs run out of line (`QB_NOINLINE`): their table walk sits on cold
  paths -- a frame destroyed unfinished, a reclaim, a drain's foreign root -- and inlined into every `~task` and into
  `run_ready()` it slowed paths that never run it (`Stream_MapCollect/512` +3.5 % on the M4, the regression gate's
  `Scope_ParallelMap` and `Stream_FilterMapReduce` cells past their thresholds). Witnessed in
  `qb-io-test-unit-scheduler-lifecycle`: a channel wake queued under one scheduler and its task destroyed under another,
  the same with none current, a timer armed under one scheduler and fired under another, a scheduler beyond the table --
  its thread's 17th -- destroying its frames while another is current, a spawned root woken under another live
  scheduler, then destroyed and cancelled by its own, and the same root queued in the current scheduler beyond the
  table, destroyed and cancelled by its owner, or in a scheduler beyond the table, cancelled by its owner from inside
  that scheduler's reset.
- **A coroutine that awaits a `task` it does not own leaves it no continuation once destroyed (Huly QB-1243).**
  `co_await t` on a task held elsewhere -- a member, a slot of a shared state, a variable of an outer scope -- set that
  task's continuation to the awaiting frame, and nothing took it back: a spawned coroutine destroyed by its scheduler
  while it waited -- `reset_coro_scheduler()`, `recycle_coro_scheduler()`, a `VirtualCore`'s end -- left the task naming
  the freed frame, which the task's completion resumed (since QB-1220, which leaves such a task to its owner; before it,
  the task's frame was destroyed twice). An lvalue await now goes through `task::operator co_await() &`, which returns a
  borrow, `detail::borrowed_task_awaiter`, a temporary of the `co_await` expression, so it lives in the awaiting frame:
  while it waits, the two frames are linked, the awaiting frame destroyed first clears the task's continuation -- the
  task then finishes into nothing, for its owner to destroy -- and the task's frame destroyed first cuts the link in its
  promise's destructor. A temporary or `std::move(t)` goes through `operator co_await() &&`, which returns the task
  itself: awaited as before, no borrow -- `t` is not moved out of its holder, so a task held elsewhere is awaited as an
  lvalue. The borrow's destructor touches the link only while it is still its own. The cost: an lvalue await stores two
  pointers at its suspension and clears two at the end of the full-expression holding the `co_await`, and the awaiting
  frame holds one pointer more for it; every task frame carries one pointer more and tests it at its destruction. A
  `coroutine_scope` child's wrapper awaits the task its own frame holds in place, `co_await std::move(inner)`: it
  borrows nothing, the frame owning that task (the borrow there cost `Scope_ParallelMap/256` 3 % on the M4). Witnessed
  in `qb-io-test-unit-scheduler-lifecycle`: a spawned coroutine awaiting a task parked on a channel, destroyed by its
  scheduler, and one awaiting a task parked on a timer across the listener's recycle (each red under AddressSanitizer: a
  heap-use-after-free at the task's completion); and two design guards of the link, a task destroyed while a coroutine
  awaits it and a task outliving the coroutine it completed for.
- **A spawned root that finishes under another live scheduler is freed once, and its owner keeps no handle to it (Huly
  QB-1243).** A root completes where it was resumed -- by a waker that queued it in the scheduler current when it fired,
  or by hand, as an `ask` reply resumes a frame inline -- and its destruction was deferred to the scheduler current at
  its final suspension. That scheduler freed it and erased it from its own ownership set, not the owner's: the owner's
  next `destroy_all_suspended()` (a reset, a recycle) read `done()` of the freed frame, and destroyed the coroutine the
  frame pool had since placed in that block; and the owner's `cancel_spawned()` of a finished root still waiting in the
  other scheduler's deferred destructions freed it, then that scheduler's drain freed it again. A drain that frees a
  root it does not own now erases it from its owner's set, and a reclaim nulls it in the other schedulers' deferred
  destructions -- both through `CoroutineScheduler::scrub_elsewhere()`, which reaches every live scheduler of the table
  and the current and destroying ones beyond it (an owner beyond the table that is neither is not reached). A drain pays
  for it only on that foreign path; a reclaim pays it each time, and with a second scheduler on the thread that is one
  set erase and a walk of that scheduler's deferred list. The teardown drain now pops its deferred destructions one at a
  time, as `run_ready()` does: it walked them with a range-for, and a destruction that cancelled another root of the
  list -- a frame whose parameter or local reclaims one, as a helper's teardown does -- erased it under the loop, which
  read past the list's new end and destroyed that root a second time. Witnessed in
  `qb-io-test-unit-scheduler-lifecycle`, each red under AddressSanitizer on the code before it: a root finished under
  another scheduler, then its owner's reset; the same freed by the other scheduler's teardown; a finished root waiting
  in the other scheduler's list, cancelled by its owner; and a teardown drain whose destruction of one finished root
  cancels another of its list (a container overflow under AddressSanitizer, one frame destroyed twice). The two reset
  witnesses also find the owner's `dump()` empty, which reads no frame: red in every build.
- **A task kept across a reset while it awaits a helper that spawns frames leaves that helper no handle to a frame the
  reset destroyed (Huly QB-1238).** `when_all` and `when_any` (their branches), a timeout (its runner),
  `make_cancellable()` (its runner), `cancellable_sleep()` and `with_deadline()` (their timers) and a scope's timed join
  (its timer) spawn frames the scheduler owns and keep each one's handle in their shared state, to reclaim it with
  `cancel_spawned()` if the awaiting coroutine goes first; a frame that completed cleared it, or a completion flag kept
  the teardown from using it. A task driven by hand, kept across `reset_coro_scheduler()` or `recycle_coro_scheduler()`
  while it awaited one of them, lost those frames to the reset with their handles still recorded, and when its owner
  destroyed it the helper's teardown reclaimed whatever frame the frame pool had placed at those addresses since -- a
  frame of an unrelated coroutine of the next scheduler, which then never finished. Each of those frames now holds its
  helper's state as its parameter, `detail::spawned_state`, whose destruction clears the slot: whether the frame ran,
  parked or never started. The detached workers of `make_pipeline()`, `async_stream::backpressure()` and `debounce()`
  had the same defect through their lease (`detail::worker_lease`): the worker built its `slot_guard` first in its body,
  so a worker the reset destroyed before it ever ran left its slot behind; the guard is now the worker's parameter.
  Since QB-1243 the inner tasks those frames awaited keep no continuation to them either. The frames the reset destroyed
  never resume such a task -- a timeout's own timer still fires and a cancelled token still resumes it; a
  `make_shared_task()` and a scope's untimed join keep no handle -- and its owner destroys it safely. Witnessed in
  `qb-io-test-unit-scheduler-lifecycle`, red on the code before it for each of the eleven helper frames: a second task
  of the same shape, started after the reset in the blocks it freed, never finished, `when_all`'s branches also
  destroyed before they ever ran, and a pipeline's worker and a backpressured stream's producer destroyed unstarted; and
  two design guards, a shared task and a scope's untimed join.
- **A connect driven by hand and kept across a reset resumes through the scheduler current at its completion, not the
  one the reset freed (Huly QB-1234).** The awaiters of `tcp::connect()`, `tcp::connect_with_socket()` and
  `tcp::starttls_connect()` cached the scheduler current at their suspension and resumed through it when none was
  current at the completion. A task that awaited one of them without being spawned, kept across
  `reset_coro_scheduler()`, saw its connect complete -- the connect's event survives the reset -- with none bound, and
  its awaiter queued it in the freed scheduler. They now resume through `schedule_via_current()`, which binds the loop's
  scheduler if none is: the rule every other waker of qb-io follows (`awaiter_base` and the channels' timed waits since
  QB-1220). No scheduler is cached any more; the suspension still binds the thread's own if none is, as it did.
  Witnessed in `qb-io-test-system-tcp-connector-loopback` (`connect()`, `connect_with_socket()`) and
  `qb-io-test-system-tls-starttls-upgrade` (`starttls_connect()`): each red under AddressSanitizer on the code before
  it, a heap-use-after-free in the freed scheduler's sets.
- **`qb/utility/abi.h` compiles without a warning under g++ on macOS: `QB_ABI_RETAIN` is applied on ELF only (Huly
  QB-1271).** The macro was `__attribute__((retain))` wherever the compiler knew the attribute. GCC knows it on Mach-O
  too, but honours it only on ELF and warns elsewhere -- "'retain' attribute ignored" on the fingerprint array -- so
  every g++ consumer on macOS building with `-Werror` failed to compile anything that includes a qb header; Apple clang
  is silent, and g++ on Linux is ELF. It now also requires `__ELF__`: on ELF `retain` (SHF_GNU_RETAIN) still keeps GNU
  ld's `--gc-sections` from discarding the fingerprint before it resolves the references a mismatched configuration
  lacks, and on Mach-O `used` already implies no_dead_strip. The same warning goes for MinGW and Cygwin GCC; a GCC on
  ELF whose assembler predates binutils 2.36 still ignores `retain` with it, as before. Witnessed in
  `qb-io-test-unit-abi-header-alone`, which pins the macro to `retain` on ELF and to nothing elsewhere -- red on the
  code before it under Apple clang, whose `retain` it spelled on macOS too -- and whose only qb include is `abi.h`, so
  under `QB_TESTS_WERROR` a g++ build of it off ELF fails on the warning.
- **A QUIC connection qb closes on a stream queue overrun or an ALPN refusal tells its peer why, with a code from the
  right space (Huly QB-1275).** A stream TX queue that overran `max_pending_stream_frames` or `max_pending_stream_bytes`
  closed with an application close carrying `disconnect_reason::buffer_overflow` cast to an integer -- past the varint
  range, so the clamp sent code 0 -- and the client's handshake check of the negotiated ALPN closed with an application
  close too, which a Handshake packet carries as APPLICATION_ERROR 0x0c (RFC 9000 §10.2.3), written from inside ngtcp2's
  `handshake_completed` callback, which ngtcp2 forbids. A server sharing no ALPN with its client answered without one
  (`SSL_TLSEXT_ERR_NOACK`) and left the client to notice. A stream queue overrun now closes with a transport
  INTERNAL_ERROR (0x1); a server sharing no ALPN refuses inside the handshake with the TLS alert
  `no_application_protocol`, CRYPTO_ERROR 0x178 as RFC 9001 §8.1 requires, and a client whose server selected none
  closes with the same alert, its check setting it and failing the callback so the read that returns writes the close. A
  failure of the TLS stack, or of a qb callback, closes with the alert raised, else with INTERNAL_ERROR -- never the
  PROTOCOL_VIOLATION ngtcp2 infers. Each side of a refusal reports `handshake_failed`: a received close that carries a
  TLS alert reads so, any other received close as `application_close`, as before. The datagram path's and the writer's
  failures close on the wire too (Huly QB-1283, above). Witnessed in `qb-io-test-system-quic-handshake`, each red on
  the code before it, by the CONNECTION_CLOSE the peer received and the reason each side reported: a stream queue
  overrun by `max_pending_stream_frames = 1` and by `max_pending_stream_bytes = 8`, a server sharing no ALPN, a server
  that selected none; and a positive control, a shared ALPN negotiated and carried by both connected events, no close
  received.
- **qb-core measures an async `onInit()`'s activation deadline and a `Supervisor`'s restart window on the monotonic
  clock (Huly QB-1199).** The activation deadline read the wall clock (`qb::wall_now()`) and the window `Actor::time()`,
  the core's sample of it, so a step of the time of day -- an NTP step, a `settimeofday`, a manual change -- moved them
  by the step. Forward, an activation failed at once (1 ms into a 1 s deadline after a 30 s step) and the window forgot
  the restarts it held, so a failure past the cap was restarted instead of escalated; back, an activation outlived its
  deadline by the step (31 s for 1 s) and the window held restarts past it, so a failure escalated. Both now read
  `qb::mono_now()` in nanoseconds (`qb::detail::mono_nanos()`), like the request deadlines; the park a core takes while
  an actor is Activating, capped by the nearest activation deadline, follows. On Linux they now leave a system suspend
  out, as every loop timer does. `Actor::time()` is unchanged: a date, the wall clock's nanoseconds; the public delays
  that read it are under Changed. Witnessed by `qb-core-test-system-delay-clock`, which steps the time of day in its own
  process -- it defines `std::chrono::system_clock::now()`, the clock every `qb::wall_now()` it links reads, as the
  system's plus a step -- and checks that each step reached `Actor::time()` before judging the delay (red on the base
  for all four cases, and for the six of the Changed entries; registered where that definition reaches qb-core: a static
  qb-core, or a shared one on ELF, over a shared standard library -- not MSVC, whose STL reads the clock in its header).
- **The async TCP connector delivers a deadline already past when an attempt arms it from the loop, not inside
  `connect()` (Huly QB-1200).** An attempt arms the connect's deadline once its TCP connect is in progress; a deadline
  already behind the clock by then -- a name resolution, which `run()` makes synchronously, longer than the timeout --
  went to `async::callback` with a zero delay, which runs its function inline, so the completion callback ran inside
  `run()`, inside the caller's `tcp::connect(...)`, re-entering it: what `deliver_failure_deferred()` prevents for every
  other failure. It now ends the connect there: the attempt's watcher is dropped -- a connect completing in the next
  turn does not win over its deadline -- and the failure is posted with `deliver_failure_deferred()`, as theirs are:
  delivered once, from the loop. The coroutine form was not affected (its completion schedules the resume). Witnessed
  by `qb-io-test-system-connector-clock` (a 1 ns timeout and an attempt started a microsecond after the build, through
  the four constructors): the completion ran inside `run()` for each; over a descriptor ready in the next turn, a
  deadline merely deferred lost to the connect, which was delivered connected.
- **`coroutine_scope::join_any()` answers the task that completed first, not the lowest completed index
  (Huly QB-1217).** Its caller is woken through the ready queue, and `await_resume()` scanned the tasks in index
  order for one marked completed: a task that finished between that wake and the caller's resume -- a loaded
  loop runs every expired timer in one pass -- was completed too, and a lower index won. A 5 ms worker at index 1
  and a 50 ms one at index 0 answered 0 whenever the loop stalled past both deadlines: the Windows gate's debug
  suite on 2026-10-31, and 4 runs in 48 with the process suspended 20-120 ms at random under MSVC Debug. Each task
  now records its rank among the scope's completions, and `join_any()` answers the lowest rank; the rank travels
  with the task through `prune_completed()`, which a remembered index would not. A scope whose tasks had already
  finished before the call answers the first of them to finish, as documented. Witnessed by two workers parked
  on channels opened 1 then 0 before the caller resumes (answered 0, now 1) and by the same stall injection: 96
  repetitions in 96 green.
- **A timed wait or a `select()` leaves nothing behind on a channel, and its watchdog dies with it
  (Huly QB-273).** A `recv_for()` that timed out, a `send_for()` that timed out, a `select()` another
  channel won and a wait reclaimed while parked all left their entry in the channel's waiter ring until a
  later send met and skipped it: a live, quiet channel accumulated one dead entry per timeout -- each
  holding a shared state or guard alive -- and every `send_for()` scanned that history to decide its fast
  path. The detached timer coroutine that guarded a timed wait lived to its deadline even when the wait was
  won at once, its `ev_timer` armed: at a 30 s timeout and ten thousand waits a second, three hundred
  thousand frames and timers in flight. The awaiter now owns its select state and its watchdog inside its
  own frame (an `ev_timer` on `listener::current`'s loop, stopped when the wait ends: the rule of
  `timer_awaiter`), retracts its entry when the watchdog fires and in its destructor while the channel
  lives, and the parked senders and select registrations are intrusive lists whose nodes live in the
  awaiters: no `shared_ptr` per entry, no spawned coroutine, no allocation of their own on `recv_for`,
  `send_for` and the variadic `select` (the vector `select` keeps one, its token list) -- nothing beyond the
  coroutine frame of the `recv_for` or `send_for` task itself -- and leaving is one O(1) unlink wherever the
  node sits. While its watchdog is armed a parked timed wait is registered in the scheduler's suspended set,
  as a `sleep()` is, so `active_count()`, `dump()`, the abandoned-frame report and `destroy_all_suspended()`
  see it as they saw the detached timer coroutine; like a `sleep()`, it must not be destroyed after its
  thread's listener. A zero or negative timeout is one cooperative turn, as `sleep(0)` is. Nothing of the
  contract moves: the FIFO order, the hand-off priority (a receiver, then a select or timed receiver, then
  the buffer), what `close()` answers to each parked party, the documented drop of a resolved-then-abandoned
  `select`. Witnessed by the census of a channel after 260 timeouts of each kind and 80 lost selects (0
  entries, against one per event before), by `listener::current.has_work()` after 128 waits won early
  against a 30 s deadline (false, against 128 armed timers before) and after a timed wait reclaimed while
  parked, and by the three cells `BM_Channel_TimedOpsWonEarly`, `BM_Channel_SelectFanIn` and
  `BM_Channel_SendForAfterRecvForHistory` of `qb-io-bench-channel-timed` (numbers in the lot's receipt).

- **`send_for()` on a move-only channel keeps its deadline beside a parked `recv_for()` (Huly QB-273).** A
  parked `recv_for()` registers as a select waiter for any `T`, and no send can hand a move-only value to one;
  `send_for()`'s fast path counted it as a taker all the same, and the plain `send()` it took parked with no
  watchdog: a `send_for(v, 100ms)` beside a `recv_for(10s)` blocked until a `recv()` came, its timeout
  ignored. It now counts a select waiter only for a copyable `T`, parks timed, and times out.

- **A value handed to a receiver reclaimed before it reads it goes to a receiver parked since, not past it
  into the buffer (Huly QB-273).** The destructors of `recv()`'s and `recv_for()`'s awaiters pushed the value
  straight into the buffer: a receiver parked behind the reclaimed one stayed parked -- a lost wake -- and a
  capacity-0 channel held a value. It now goes through the one hand-off first (a waiting receiver, then a
  select or timed receiver) and into the buffer only when nobody can take it.

- **A select hand-off whose copy or move throws leaves the select parked (Huly QB-273).** The select
  waiter's node was unlinked before its `std::any` was built, so a payload whose copy or move threw left a
  single-channel `select()` parked for good, for a send that had failed. The value goes into its `std::any`
  first; the sender sees the exception and the waiter stays linked for the next send.

- **An empty write arm is answered by `eos` over TLS as over TCP: the stream hands no transport an empty write
  (Huly QB-1176).** `ready_to_write()`, or `publish()` with no operand, while nothing is queued is how a component
  asks to be told that its output has drained -- qbm-http's HTTP/1.1 and HTTP/2 servers close an idle connection
  that way when they drain, its WebSocket close path delivers a queued Close that way. `stream::write()` and
  `ostream::write()` handed the transport the empty buffer: a 0-byte `send()` answers 0 and the write path reported
  `eos`, but a 0-byte `SSL_write()` fails, the TLS socket returned -1, and the io layer read the failure through
  whatever errno the thread held last -- a would-block re-armed the write on every turn and `eos` never came, any
  other value disposed a healthy connection. Both now return 0 without calling the transport when nothing is
  pending, the TCP outcome on every transport (the UDP transport already did), so the TLS socket is never handed an
  empty write, the invariant its own comment stated. Nothing relied on the call: an empty `send()` or file write
  does nothing but report a connection already dead, which the read path reports as well, and an empty TLS write
  could at most step a handshake still in progress, which a session's reads drive (a client's, its connector or
  its blocking connect), never an empty write. `qb-io-test-system-tls-text-roundtrip`
  holds it: a TLS session that arms an empty write must hear `eos` once, stay connected and answer the next line,
  and the TCP twin is the control. On the previous source the TLS case was disconnected (no `eos`) on g++ 14
  (release, ASan+UBSan, TSan) and MSVC 19.51; the TCP case passed on both.

- **On macOS a `sleep` or an `async::callback` no longer ends before its delay measured on `qb::mono_now()` (Huly
  QB-1181).** The event loop arms and fires every timer on its own clock, and on macOS that clock was `CLOCK_MONOTONIC`
  -- there the wall clock less the boot time: it steps by the microsecond and runs fast or slow with every correction
  the system's time daemon (`timed`) makes to the wall clock -- while `qb::mono_now()` (libc++'s `steady_clock`) reads
  `CLOCK_MONOTONIC_RAW`, the hardware counter, never corrected. Measured on an M4: the two clocks 8.3 s apart, the
  loop's running 16.6 ppm fast from the frequency `timed` set at one correction, and during a +27.65 ms correction the
  suite's lower bounds missed by 4 to 27 µs (`FixedDelayChainHonoursElapsedLowerBound` 49 973 125 ns for 50 ms; the test
  kit's timeouts and `spawn_on`'s too); during the 16.6 ppm one every 100 ms `async::callback` lasted 1.6-1.8 µs less on
  `steady_clock` than on the loop's clock, and 19 ns at most with the fix. Load had nothing to do with it, nor a stale
  cached time: every arm already refreshes the loop's clock. The loop (qev) now reads `EV_MONOTONIC_CLOCK`:
  `CLOCK_MONOTONIC_RAW` on Apple -- the clock `steady_clock` reads, as `CLOCK_MONOTONIC` is on Linux and
  `QueryPerformanceCounter` on Windows -- so such a wait of `d` never ends before `d` on `qb::mono_now()`. A build whose
  `steady_clock` reads another clock (libstdc++ on macOS: `CLOCK_MONOTONIC`) defines it when it compiles the loop,
  `-DCMAKE_C_FLAGS=-DEV_MONOTONIC_CLOCK=CLOCK_MONOTONIC`. Timers across a system sleep behave as before: both clocks
  count it. Two deadlines stayed on the wall clock, `with_timeout`'s time left once `updateTimeout()` recorded activity
  and the TCP connector's: Huly QB-1194 (below) moved them. `ev_now()` itself, the loop's wall-clock time, is re-read
  from the wall clock every half second and runs on the loop's clock in between, so on macOS it now drifts from the wall
  clock by the rate of a correction under way and moves back or forward by up to half a second times that rate at the
  next read (8.3 µs at 16.6 ppm, 270 µs or more at the 540 ppm or more the +27.65 ms correction ran at), as it has on
  Windows since qev 5.1.0 (qb 3.2). The pass got cheaper on macOS: control against candidate on an M4 (3 copies a side,
  seeded order, quiet host), `qev-bench-pass` over 12 rounds (A/A at most 2.8 %): a pass holding a far timer 25.3 ->
  23.7 ns, `ev_now_update` 20.25 -> 16.1 ns, an arm with its refresh 23.1 -> 19.3 ns, and the pass an embedder hands its
  own reading (`ev_now_set`, qb's listener near a deadline) 24.8 -> 24.4 ns, no measurable difference -- that one was
  1.5 ns SLOWER until `ev_now_set` stopped losing a coin toss: with a clock whose tick is about one pass long (41.7 ns
  against ~24) the same reading comes back several passes in a row, and "is it later" (`>`) was a branch the predictor
  lost. The form measured on the M4 took the later of the two without a branch, which on x86 -- where the branch was never
  missed -- put a load and a 4-cycle `maxsd` on the dependency chain of the pass: `qev-bench-pass` `timer+set` 21.3 ->
  22.4 ns and `timer+set0` 8.9 -> 10.4 on an i9-12900K under g++ 14 (3 copies a side, 8 rounds, seeded order, A/A at
  most 1.9 %). The loop compares with `>=` instead: an equal reading goes the way a later one goes, the branch is taken
  on every pass unless the clock steps back, on every architecture, and the clock still never steps back; on x86 the
  two shapes read what they read before the change (21.3 -> 21.3 ns and 9.0 -> 9.0, ratios 1.000 with CIs [0.988, 1.007]
  and [0.973, 1.023], every other shape level; the same host, 4 sides, 96 launches). On the M4 (Apple clang 21, 10
  rounds, A/A at most 3.0 %) `>=` holds once the comparison carries no `ecb_expect`: with the hint, Apple clang's
  cold-code splitting moved the whole path into an outlined call, `timer+set0` 9.90 -> 11.00 ns (+11 %, CI [1.095,
  1.131]) against the branchless form; without it `timer+set` reads 25.00 -> 24.55 ns (-1.8 %) and `timer+set0` 9.90
  -> 9.95 (level), `qb-io-bench-timer-dispatch` level in every case, `>` at the same clock 26.80 (+7.2 %, the coin
  toss, in the same session). MSVC compiles the same code either way (`ecb_expect` is empty there). Re-read on x86
  under g++ 14 (an i9-12900K, qev's `bench-pass` at 3cf924c, 25f4d97, 8d47145 and this form, 3 physical copies a side,
  8 rounds in a seeded order, A/A at most 1.7 %), the hint is what keeps the common store as the fall-through there:
  without it g++ lays the keep case out as the fall-through and the store as an out-of-line block, a taken jump there
  and a taken jump back on every pass, `timer+set0` 8.80 -> 9.75 ns (+10.8 %, CI [1.090, 1.137]), `timer+set` level
  behind its clock read. So the compare carries `ecb_expect_true` everywhere but Apple clang (`defined(__clang__) &&
  defined(__APPLE__)`, where the line is the M4's): `timer+set0` 8.80 ns again (1.000 [0.989, 1.029]), every other
  shape level; clang 19 on Linux compiles the two forms to the same bytes, MSVC 19.51 to the same 33 instructions.
  `qb-io-bench-timer-dispatch` over 8 rounds (A/A at most 0.64 %): 1024 timers armed, then drained, 63.9 -> 55.9 µs; a
  `with_timeout` re-armed 23.6 -> 19.2 ns; a 1 ns `callback` from its arm to its fire 1007 -> 80 ns, the old clock's 1
  µs step a timer had to wait out. `ListenerTimerGate.TheLoopsClockIsTheClockOfMonoTime`
  (`qb-io-test-unit-listener-timer-gate`) holds the fix: a reading of the loop's clock between two of `qb::mono_now()`
  lies between them -- red before, the loop 8 307 983 µs ahead, and red again when the change is reverted, when only the
  read is, when the guard never selects it, and when the clock is `CLOCK_UPTIME_RAW` (which leaves the system's sleep
  out). `readme/0_foundations/time.md` says which clock the loop reads on each platform.

- **A step of the time of day no longer cuts `with_timeout`'s idle timeout or the TCP connector's deadline short, or
  stretches them (Huly QB-1194).** `with_timeout` dated an activity by the loop's time of day (`ev_now()`) and the
  async TCP connector its deadline by the system's (`ev_time()`): both the wall clock, so a step of it -- an NTP or
  `timed` `settimeofday` (+58.2 ms on a Mac on 2026-10-29), a manual change -- between an activity and the timer's
  fire shortened an idle timeout by the step, or lengthened it, and moved a connect deadline, and each address's share
  of it, the same way across the name resolution `run()` makes first or between two addresses. Both now read the clock
  the loop's timers run on: `updateTimeout()` and `setTimeout()` record a reading of `ev_clock_now()` -- one clock read
  where `updateTimeout()` made two calls, a refresh of the loop's clock and a read of its time of day -- and the time
  left is measured against the next one; the connector's deadline is `qb::mono_now()` plus the timeout
  (`qb::detail::mono_deadline_after`, which rounds the loop's seconds to the nanosecond: a timeout under about 26 days
  comes back exact, where truncating can lose one, 1001 ms). On Linux the loop's clock (`CLOCK_MONOTONIC`) leaves a
  system suspend out, so these two deadlines now leave it out, as every loop timer does: a session idle before a
  suspend times out once its timeout has passed in running time, where the wall clock timed it out at the timer's first
  fire after the resume (on macOS the loop's clock counts a sleep). A fire with no activity recorded is the timeout and reads no clock: every
  `async::callback`'s, every `ScopedTimeout`'s, and one the derived class re-armed by hand, whatever span the timer
  was configured for. A connect timeout past the monotonic clock's end -- `qb::duration::max()` -- is no deadline and
  arms no timer, where the wall clock armed one for the 292 years left. The tests move the time of day the code read,
  never the system's: `qb-io-test-system-timeout-clock` injects the loop's (through qev's `ev_now_set`) and the
  system's too (the `ev_time()` the file compiles, which `with_timeout` never read: one that did would read the
  injected one) -- red before, a 30 s step back left a 300 ms idle timeout unfired
  after 3 s, a 0.6 s step forward fired a 1.2 s one 0.80 s after the activity, and a timer configured for 4 x 10^9 s
  and re-armed by hand for 10 ms with no activity recorded had not fired when the 2 s pump ran out -- and `qb-io-test-system-connector-clock` the
  connector's `ev_time()` -- red before, a 0.4 s step forward ended a 0.6 s connect at 0.200 s through each of the
  four constructors, a 30 s step back left it running after 3 s, over two silent addresses a 2 s step forward made the
  first give way after 2.00 s instead of its 3 s share, and the longest timeout armed its deadline (over two addresses,
  the first one's share too); the `EvSeam` cases of
  `qb-core-test-unit-time` pin the seam. No deadline of qb's library reads `ev_now()` any more (the loop's libevent
  compatibility layer, off by default, keeps its own reads); the loop (`qb/src/qb/ev/`) is unchanged. Measured on an
  M4 against the base (3 copies a side, seeded order, 8 rounds, quiet host, three sessions, one with functions and loops
  aligned to 64 bytes): `updateTimeout()` (`qb-io-bench-timer-dispatch` `BM_WithTimeout_Rearm`) 19.2 -> 15.5 ns every
  time (A/A at most 1.3 %); a callback from its arm to its fire 79.1 -> 78.9 ns and 1024 timers drained, level.
  Both binaries run once more under each backend of the per-backend matrix (`-DQB_IO_EV_TEST_BACKENDS`, epoll and
  io_uring in qb's Linux CI), which now stands last in `tests/io/system/CMakeLists.txt`: it passes over a target
  declared below it without a word, and the two were declared below it -- green 10 runs in 10 under each on Linux.

- **qb's event loop and another libev linked in one program each run their own code (Huly QB-1139).** The
  embedded copy of the loop (qev) exported libev's own names, `ev_run`, `ev_loop_new` and 71 more, so a program
  that also linked a real libev -- or any library that bundles one -- held two definitions of each, and the link
  line chose: measured on ld64, a foreign archive linked first made qb's loop call the foreign `ev_loop_new`
  ("libev event loop cannot be initialized"), with a `duplicate symbol` warning and an exit of 0 from the
  linker; GNU ld and MSVC refuse the second definition. A real libev's `struct ev_loop` is not qev's, so where
  the link went through, the first `ev_run` was a memory corruption. The embedded copy now links every name it
  exports as `qb_` + libev's name (`qb_ev_run`): its generated `ev_config.h`, which every translation unit that
  includes `<qb/ev/ev.h>` reads first, carries a `#define` per name, the prefix-header form BoringSSL ships.
  Source is unchanged -- code that includes qb still writes `ev_run`, and a libev program still ports with one
  include-path edit -- and so is the standalone qev. A translation unit that includes qb speaks qb's loop; one
  that does not reaches the other libev, and the two no longer share a link name. Two tests hold it:
  `qb-io-test-unit-embedded-loop-prefix` links a stand-in libev BEFORE qb and checks both sides (it fails as
  above without the renaming), and `qb-io-test-unit-embedded-loop-symbols` reads the built `libqb-ev` with the
  toolchain's nm, or dumpbin under MSVC, and fails on any exported `ev_*` or wepoll `epoll_*` the list misses
  (`cmake/check_symbol_prefix.cmake`, registered by `qb_add_symbol_prefix_test()`). Binary compatibility does
  not move: a minor release already changes the link-time version symbol, so every object is rebuilt against
  the qb it links (`VERSIONING.md`).

- **A libngtcp2 built against another OpenSSL major than qb's disables QUIC at configure time instead of crashing at
  the first handshake (Huly QB-1179).** `FindNgtcp2.cmake` and `find_package(OpenSSL)` searched independently, and
  nothing compared the OpenSSL that `libngtcp2_crypto_ossl` links with the one qb found. A Homebrew update moved
  libngtcp2 onto `openssl@4` while qb kept finding `openssl@3`: the configure and the build were green, and every QUIC
  binary loaded `libssl.3` and `libssl.4` and crashed in `SSL_set0_rbio` of `libssl.4` on an `SSL` of `libssl.3`
  before its first test (measured on macOS, QB-1175). `FindNgtcp2.cmake` now reads the OpenSSL the helper links
  (`Ngtcp2_OPENSSL_MAJOR`, and `Ngtcp2_OPENSSL_LIBRARY` where the listing gives a path) from its dependency list with
  `otool -L` or `readelf -d` / `objdump -p` (static archives and Windows are not read: no answer, never a guess), and
  `qbDependencies.cmake` reads qb's own `libssl` the same way. Two majors disable QUIC with a warning naming both
  libraries, the `OPENSSL_ROOT_DIR` to pass where a path is known, and the cached OpenSSL entries an existing build
  directory keeps (`--fresh`); `QB_REQUIRE_FEATURES=ON` makes it a configure error. Two copies of one major -- a
  static `libssl` in qb beside the helper's shared one, or, on macOS, one major from two prefixes -- keep QUIC with a
  warning: qb on `openssl@4`'s `libssl.a` beside libngtcp2's `libssl.4.dylib` was measured on macOS, its four QUIC
  binaries green. `qb-io-test-unit-ngtcp2-openssl-listing` reads the parser on twenty listings, the verdict on
  fourteen pairs of readings and the reader's tool fallbacks through stand-in tools, then qb's own `libssl` -- which
  must read wherever it is a versioned libssl and a tool exists, so an ELF reader that reads nothing fails on every
  Linux lane -- and, where the configure compared them, the helper: what the module reads now must be what the
  configure read (a library removed since the configure, or replaced by one that reads otherwise, asks for a
  reconfigure), the verdict the one it acted on, QUIC enabled unless they are two majors, and a helper the module read
  nothing from must name no libssl in the tool's own listing. `INSTALL.md` and `readme/3_qb_io/quic_transport.md` say
  so. (A build directory configured before a library upgrade kept that verdict until it was reconfigured, and only
  libssl was compared: QB-1185, below.)

- **qb compiled the OpenSSL headers of another installation than the one it found and linked (Huly QB-1180).** On
  Homebrew, `-DOPENSSL_ROOT_DIR=$(brew --prefix openssl@4)` set every cache entry and the link to openssl@4 4.1.0, but
  `-isystem /opt/homebrew/include` -- nlohmann_json's include directory, and GoogleTest's and Google Benchmark's from
  Homebrew -- came first on the compile lines, and `/opt/homebrew/include/openssl` is openssl@3's: all 121 qb
  translation units that include an OpenSSL header compiled 3.5.9 against the 4.1.0 libraries (each preprocessed with
  its own compile command), and OpenSSL 4.1's deprecations went unseen. The link order is the `-isystem` order, so:
  qb-io lists `OpenSSL::SSL` and `OpenSSL::Crypto` first and the header-only `qb-nlohmann`, whose directory is often
  the whole prefix, last; `qb_add_test()` and `qb_add_benchmark()` link the found OpenSSL (`qb-found-openssl`, an
  interface target every directory sees -- `OpenSSL::SSL` is imported, so a qbm module's directory does not), then
  GoogleTest or Google Benchmark -- a fetched one, as the sanitizer presets use, must precede the prefix, where
  Homebrew's other version sits; an independent review caught a first version that linked it after the dependencies,
  which made both sanitizer trees compile googletest 1.18's headers against the fetched 1.15.2 library and fail to
  link -- then the target's dependencies. Measured the same way: 122 of 122 qb translation units that include OpenSSL
  see 4.1.0, and so do all of the qbm-http, qbm-pgsql and qbm-redis superbuilds' (259, 172 and 173, qb's included) and
  the benchmarks' (13). `qb-io-test-unit-openssl-headers` checks it where it can on every lane: the headers' version
  is the configure's (major and minor, and the patch from 3.0), the library run is of their major and no older a
  minor, and its first dependency is a decoy SYSTEM include directory whose `opensslv.h` is an `#error`, which a
  helper that stops linking the found OpenSSL first reaches -- except where the found OpenSSL lives in a directory
  the compiler searches by itself (a distribution's `/usr/include`): CMake writes no flag for it and the compiler
  reads it after every `-isystem` directory, so no order puts it first, the decoy is not linked (its first version
  failed to build on every Linux host with a system OpenSSL, found by the integration's WSL gate) and the version
  check is the contract; `qb-io-test-unit-openssl-link-order` reads qb-io's link
  order itself (nothing with an include directory before OpenSSL, `qb-nlohmann` after every dependency with a
  directory of its own). Six mutants, each caught: a test's OpenSSL not linked first, qb-io appending OpenSSL,
  `qb-nlohmann` not last, GoogleTest after the dependencies (the sanitizer link), a benchmark's OpenSSL not linked
  first (11 benchmark units back on 3.5.9), and the helper keyed on the imported target (111 qbm-http units back on
  3.5.9) -- the last two by the census alone. A consumer's own target needs the same order, and an `-I` directory or
  `CPATH` holding the prefix outranks every system directory whatever the order: `INSTALL.md` says so.

- **The OpenSSL check behind QUIC re-runs when a library it read changes, compares libcrypto too, reads the library
  dyld loads, and an installed qb repeats it for its consumer (Huly QB-1185, QB-1183).** Five holes the reviews of
  QB-1179 left, each measured on its base (`a1ba1d5b`) with a planted Homebrew keg:
  - A build directory configured before a libngtcp2 upgrade kept its verdict: once the `opt/` link moved onto a keg
    linked to openssl@4, `cmake --build` printed "no work to do" with Ninja and with Unix Makefiles and QUIC stayed on.
    The files read -- each library as found, the file it resolves to, on macOS its install name and that name's file,
    and qb's `opensslv.h` -- are now inputs of the configure (`CMAKE_CONFIGURE_DEPENDS`): a rewrite, a moved link or a
    removal re-runs it at the next build. qb's OpenSSL files are inputs with libngtcp2 or without it.
  - Homebrew caches Cellar paths, and the cleanup after an upgrade removes them: the next build stopped on "missing and
    no known rule to make it" (Ninja) or "No rule to make target" (Make), for good, for libngtcp2's keg as for
    openssl@3's. A cached path the search itself had found (recorded then) whose file is gone is now searched again --
    `FindNgtcp2.cmake`'s entries, and the `OPENSSL_*` ones of qb's `find_package(OpenSSL)`, now `_qb_find_openssl()`,
    with pkg-config asked again (FindPkgConfig kept its answer, which named the removed directory) -- and, found nowhere
    else, the configure stops and names it, with the remedies, and keeps stopping until a search finds it, its feature
    is turned off (`QB_WITH_QUIC=OFF` for libngtcp2, `QB_WITH_SSL=OFF` for OpenSSL) or the build directory starts
    afresh: a build directory that had the library does not go on building without it. One set by hand or by a parent
    project, as a superbuild names a library it builds, is kept as given, and said; only existing files become inputs,
    so the build converges. A build directory configured before this change has recorded nothing: one `--fresh` starts
    it. Argon2, zlib, zstd and brotli are searched again the same way since QB-1192, below.
    Measured on real qb trees, both generators: the build re-runs the configure, finds the new keg, links and passes
    the next build untouched.
  - On macOS the check read the file the configure found, while a binary loads the install name it records: Homebrew's
    search gives a Cellar path whose install name is the `opt/` link, so after an upgrade that keeps the old keg the
    check read the old library and the programs loaded the new one. `_ngtcp2_loaded_file()` reads the file the install
    name (`otool -D`) names when it exists.
  - Only libssl was compared. A half-cleared cache (`cmake -U OPENSSL_SSL_LIBRARY -DOPENSSL_ROOT_DIR=openssl@4` over an
    openssl@3 tree) kept libcrypto.3 beside libssl.4 and the 3.5.9 headers: the configure was green with QUIC on, and
    `qb-io-test-system-ssl-socket-loopback` and `-tls-peer-verification` crashed (SIGSEGV), `-quic-handshake` too
    (SIGBUS). Every libssl and libcrypto major read on both sides must now be one; the module reports the helper's
    libcrypto as `Ngtcp2_OPENSSL_CRYPTO_MAJOR` and `Ngtcp2_OPENSSL_CRYPTO_LIBRARY`, and the warning names each library
    (qb's own pair split -- its TLS then loads both, QUIC or not -- now stops the configure before QUIC is considered:
    QB-1190, below).
  - `QB_REQUIRE_FEATURES=ON` on two majors, what qb's CI lanes configure with, was measured by hand only. The QUIC
    decision moved from `qbDependencies.cmake` into `cmake/qbOpenSSL.cmake` (`_qb_decide_quic()`, a macro of the same
    code, beside `_qb_find_openssl()`), and `qb-io-test-unit-quic-openssl-verdict` drives both on libraries planted in a
    scratch root through a languageless fixture that runs qb's own `FindNgtcp2.cmake`: two majors fail the configure
    under `QB_REQUIRE_FEATURES=ON` and warn without it, one major and two copies do not fail, the half-cleared cache is
    two majors, and -- in a Homebrew-shaped planted root searched by qb's `FindNgtcp2.cmake` and CMake's `FindOpenSSL`,
    with Ninja and Unix Makefiles where their tools are found -- `cmake --build` re-runs the configure on each change
    above, finds an upgraded library where the upgrade put it (pkg-config's answer refreshed, for OpenSSL and
    libngtcp2), stops on one found nowhere and goes on once it is back, keeps a path set by hand, and converges -- qb's
    OpenSSL alone, with no libngtcp2, included. It runs on every CMake from the 3.24 floor: FindOpenSSL before 3.31
    calls `pkg_check_modules()` whether pkg-config was found or not, and the fixture, which turns pkg-config off to keep
    the searches in the planted root, failed there on the unknown command (3.24.4, Ubuntu 24.04's 3.28.3); it now
    answers that call with a command that does nothing, as 3.31 asks only once pkg-config is found, and the superproject's
    `cmake-floor` lane runs the build contracts on 3.24.4 and 3.28.3. Its cases that do not test the openssl command
    name one as a parent project's variable, so no configure makes an RSA key to choose one, and both fixtures' library
    and header searches skip the directories of the environment's PATH, where nothing is planted: on WSL, whose PATH
    carries Windows' directories, each search cost 0.3 s, and the test took 118 s there (11 s now; found-libraries 76 s,
    3 s now). Their timeouts follow, 120 s and 60 s, from the longest measured (two copies on one core: 19 s, 6 s).
  - An installed qb built with QUIC re-ran `find_dependency(Ngtcp2)` at its consumer and compared nothing (QB-1183).
    The generated `qbConfig.cmake` now gives the same verdict on the readings of the `FindNgtcp2.cmake` installed
    beside it and the OpenSSL the consumer links -- not the one qb was built against, which the OpenSSL-major check
    above it holds -- and warns, naming both majors: QUIC is compiled into qb, the consumer cannot turn it off (qb
    not found since QB-1256, under Changed).
    `qb-io-test-unit-installed-quic-openssl` generates the file from its template and runs eleven consumers.
  A number that is not the release's major (FreeBSD's base `libssl.so.30`) is compared as it reads; such hosts are
  outside the supported platforms. A library replaced at the same path by a file older than the build directory is not
  seen by the build tool; `qb-io-test-unit-ngtcp2-openssl-listing`, which now reads libcrypto, install names and the
  configure's inputs too, reports it. Nine rounds of independent review, the last finding no defect; 39 mutants of the
  fix, planted one at a time, each caught; on macOS arm64 (`cmake -S qb`, openssl@4): Release 255 registered / 255
  executed / 0 skipped, ASan+UBSan 256 / 256 / 0, TSan 255 / 255 / 0, no compiler warning, no sanitizer report.

- **On Windows, a libngtcp2 whose OpenSSL helper imports another OpenSSL major than qb's disables QUIC at configure time,
  as on Linux and macOS (Huly QB-1184).** QB-1179's reader read nothing under `WIN32`: a vcpkg triplet carries one
  OpenSSL, but MSYS2's packages, or an installer's OpenSSL DLLs beside vcpkg's, can load `libssl-3-x64.dll` and
  `libssl-4-x64.dll` into one process, the pair that crashed at the first QUIC handshake on macOS (QB-1175). The
  library found there is an import library: `FindNgtcp2.cmake` now reads the DLL name it records -- MinGW's carries a
  suffix its `.dll.a` lacks (`libngtcp2_crypto_ossl-0.dll`) -- in the `bin` directory beside its `lib` directory,
  vcpkg's and MSYS2's layout, or beside it, and lists what that DLL imports with `objdump -p` where the toolchain names
  one (MinGW's), else `dumpbin /DEPENDENTS` beside MSVC's linker or on `PATH`, else `llvm-objdump -p`; OpenSSL names its
  DLLs `lib<name>-<major>[_<minor>][-<arch>].dll`, read in any case. qb's own side stays its headers' major there. Two
  majors disable QUIC with the warning naming the import library and the DLL read, its remedy removing the entries
  FindOpenSSL caches on Windows (`OPENSSL_INCLUDE_DIR`, `LIB_EAY*`, `SSL_EAY*`), and the helper's import library and DLL
  are inputs of the configure there too. vcpkg keeps an empty verdict: on the root `release` preset (vcpkg's ngtcp2
  1.23.0 on OpenSSL 3.6.3, MSVC 19.51) the helper's DLL reads OpenSSL 3, release and debug, and QUIC stays enabled,
  silent. The build now plants, on Windows only, a libngtcp2_crypto_ossl stand-in importing a `libssl-4-x64.dll` and a
  `libcrypto-4-x64.dll` it builds beside it, and one importing OpenSSL 3, named apart from their import libraries as
  MinGW names them: on the base, `qb-io-test-unit-ngtcp2-openssl-listing` read nothing from them and
  `qb-io-test-unit-quic-openssl-verdict`'s configure on the first kept QUIC on, silent, `QB_REQUIRE_FEATURES=ON`
  passing; both now read OpenSSL 4, disable QUIC and fail the required configure, and the second rewritten onto
  OpenSSL 4 re-runs the configure at the next build. Off Windows the same cases run on a Windows target
  (`CMAKE_SYSTEM_NAME`), with the dumpbin and objdump listings, the tool order and the import-library layouts through
  stand-ins; 24 mutants of the change, planted one at a time, each caught on Windows (MSVC) and on WSL2 (g++ 14).
  Still not checked on Windows: qb's own libraries (a cache cleared in part), an import library whose DLL is in neither
  place, a static triplet, which file of a DLL's name the loader takes at run time, and a DLL loaded by name at run
  time. An installed qb's consumer reads the helper's DLL on Windows too, through the `FindNgtcp2.cmake` installed
  beside `qbConfig.cmake`, and Windows joins Darwin and Linux among the systems whose readings are measured against
  qb's major (QB-1256's rule): OpenSSL's own build names its DLLs by its release's major (`libssl-3-x64.dll`,
  `libssl-1_1-x64.dll`), while a consumer's own libraries are not read there, its headers' major standing in, which
  the OpenSSL-major check has held to qb's. A libngtcp2 off qb's major then gets its own remedy alone, where both
  sides' were printed; `qb-io-test-unit-installed-quic-openssl` has a Windows consumer for it, which replaces the
  Windows twin QB-1256's fix gave its case for a libngtcp2 moved onto OpenSSL 4 after the install (both remedies, the
  rule this changes); that case keeps naming Linux.

- **qb's configure stops when its OpenSSL headers, libssl and libcrypto are not one major, QUIC or not: a cache cleared
  in part configured and built a TLS that crashed (Huly QB-1190).** FindOpenSSL caches `OPENSSL_INCLUDE_DIR`,
  `OPENSSL_SSL_LIBRARY` and `OPENSSL_CRYPTO_LIBRARY` apart, so one removed from the cache while `OPENSSL_ROOT_DIR` moved
  to another OpenSSL is found there and the other two are kept. Measured on macOS on the base (`89caeeed`, QUIC off):
  `cmake -U OPENSSL_SSL_LIBRARY -DOPENSSL_ROOT_DIR=openssl@4` over an openssl@3 tree configured and built green with the
  3.5.9 headers, `libssl.4` and `libcrypto.3`, and `qb-io-test-system-ssl-socket-loopback` and `-tls-peer-verification`
  crashed (SIGSEGV); `libssl.3` with `libcrypto.4` crashed both (SIGBUS); the 4.1 headers over the 3.5.9 libraries
  failed to link. QB-1185 refused that only for QUIC, and only beside a libngtcp2. `_qb_check_openssl()`
  (`cmake/qbOpenSSL.cmake`) now reads the libssl and the libcrypto as the QUIC check reads libngtcp2's --
  `FindNgtcp2.cmake`'s reader, on macOS the file the install name names -- and compares the number each file name
  carries with the one the headers name their libraries with (`OPENSSL_SHLIB_VERSION`, `SHLIB_VERSION_NUMBER` on 1.1,
  else the release's major: a build may number its libraries apart, as quictls names 3.1's `libssl.so.81.3`); when they
  are not one, the configure stops, naming the three entries, their paths and majors, and the remedy -- remove all three
  from the cache, or `--fresh` -- whatever `QB_REQUIRE_FEATURES` says: a cache that contradicts itself, not a missing
  feature, and a build without TLS is not what was asked for. A static archive, or a library no tool reads, takes its
  headers' major. Compared on Linux and macOS, where a library's file name carries that number; not on other systems
  (FreeBSD names OpenSSL 3's `libssl.so.30`) nor for LibreSSL (its libssl and libcrypto are numbered apart), which the
  configure says, and not on Windows, where nothing is read. Headers older than qb's minimum, OpenSSL 3.0 (`crypto.h`
  declares `EVP_MAC`'s deleters, `crypto.cpp` calls `EVP_MAC_fetch()`), whose majors disagree are refused for that
  instead, the message naming the minimum and another OpenSSL as the remedy: a release that old may number its
  libraries apart from itself -- RHEL 7 and Amazon Linux 2 name 1.0.2k's `libssl.so.10` -- and the cache cleared would
  not have helped; one whose majors agree is not refused at configure time, as before (its compile fails).
  `_qb_decide_quic()` takes qb's unread libraries as the
  check took the headers. The files read are inputs of the configure, the install names on macOS included, so a package
  update is checked again at the next build. `_qb_decide_quic()` compares only when qb's own `FindNgtcp2.cmake` ran the
  search -- a parent project's module defines none of its readings, and the reader's functions are now defined QUIC or
  not -- and its warning no longer mentions qb's own pair, refused before it. `qb-io-test-unit-quic-openssl-verdict`
  drives the check on planted libraries: each shape measured, beside a libngtcp2, without one and with QUIC off; a
  static and an unread library; the remedy, by `-U` and by `--fresh`; LibreSSL, another system and a parent's module not
  compared; a 1.0.2k numbered as RHEL 7's and 1.1 headers beside OpenSSL 3's libssl refused for their age; and with
  Ninja and Unix Makefiles, a libcrypto or `opensslv.h` rewritten onto another major stops the next build until it is
  back, and on macOS so does an `opt/` link moved under qb's libssl.
  `qb-io-test-unit-ngtcp2-openssl-listing` re-reads the check's readings and inputs on the host. Two rounds of
  independent review, the second finding no code or test defect; 20 mutants of the check, planted one at a time beside a
  green control, each caught. On macOS arm64, `cmake -S qb` with openssl@4 4.1.0 and QUIC on, at the tip of this lot
  (QB-1190, QB-1192, QB-1175): Release 257 / 257 / 0, ASan+UBSan 258 / 258 / 0, TSan 257 / 257 / 0 (registered /
  executed / skipped), no compiler warning, no sanitizer report; the superproject's OpenSSL, QUIC and build-contract
  tests 10 / 10.

- **A build directory whose Argon2, zlib, zstd or brotli an update removed searches it again instead of failing for
  good; found nowhere else, the configure stops and names it (Huly QB-1192).** QB-1185 did this for OpenSSL and
  libngtcp2 only. Homebrew's searches cache versioned Cellar paths -- pkg-config gives
  `/opt/homebrew/Cellar/argon2/20190702_1/lib/libargon2.dylib`, and likewise brotli's -- and the cleanup after an
  upgrade removes them. Measured on the base with copied kegs (no brew run): after the upgrade, `cmake --build` stopped
  on "'.../Cellar/zlib/1.3.2/lib/libz.dylib', needed by ..., missing and no known rule to make it", every time; an
  explicit reconfigure kept the cached paths (a `find_*` call never searches a cached value again) and failed at
  generate ("Imported target ZLIB::ZLIB includes non-existent path"). `cmake/qbFoundLibraries.cmake` now holds QB-1185's
  `_qb_forget_vanished()` and `_qb_record_found()`, moved from `cmake/qbOpenSSL.cmake`, and `_qb_find_again()`, which
  qbDependencies.cmake's `_qb_find_argon2()`, `_qb_find_zlib()`, `_qb_find_zstd()` and `_qb_find_brotli()` call instead
  of a bare `find_package()`: a path the search itself found is recorded; when its file is gone the entry is searched
  again with pkg-config asked again, and when the package this build directory had found is not found any more, the
  configure stops, naming each entry still missing and the way out (`QB_WITH_ZSTD=OFF`, `QB_WITH_BROTLI=OFF`;
  `QB_DEPS_FETCH_FALLBACK=ON` with `QB_INSTALL=OFF`, or `QB_WITH_COMPRESSION=OFF`, for zlib; for Argon2, which has no
  switch, `-DCMAKE_DISABLE_FIND_PACKAGE_Argon2=ON`), and keeps stopping until it is found: a build directory that had
  the library does not lose it silently (`QB_HAS_ARGON2` is a public compile definition). A package it never had (a
  stray header without its library) stops nothing, nor does one found again however -- FindZLIB's own `ZLIB_LIBRARY`
  override, a debug zlib gone beside the release one -- nor a zlib qb builds from source (`QB_DEPS_FETCH_FALLBACK`, in a
  build that installs nothing) or a parent project provides (its `ZLIB::ZLIB` is then the one qb links, as it was while
  the lost path stayed cached), nor a package turned off (`CMAKE_DISABLE_FIND_PACKAGE_<Package>`: find_package()
  searches nothing, so nothing is searched again or said, and the configure goes on as for a package never found -- a qb
  CI lane configures without OpenSSL so). Every file the search produced -- each library, and each include directory's
  header -- is an input of the configure, so the removal re-runs it at the next build; a path set by hand or by a parent
  project is no input (a superbuild's own library would re-run the configure at each of its rebuilds) and is kept as
  given, as before, the configure now saying how to search for it again. An include directory counts as gone when the
  header its search looked for is, though the directory stays (a shared prefix from which a package's removal took its
  headers): `<entry>/<file>`, applied to OpenSSL's `OPENSSL_INCLUDE_DIR` too, whose stop now waits, like the others, for
  an OpenSSL this build directory had found -- stray headers, or libraries it never found headers for, never stop it,
  however many configures saw them; a build directory QB-1185's code configured counts as had when what FindOpenSSL
  needs to find one, the headers and libcrypto, was each recorded or set by hand. Where the search found the headers in
  an Apple framework (`openssl.framework`), the header is checked under its `Headers`, as QB-1185's code recorded the
  framework. A static OpenSSL whose libraries name zlib (`-lz` in its pkg-config) has FindOpenSSL search zlib itself
  (CMake 3.26 and later), before qb's zlib search, and link it: what that search finds is recorded, from the first
  configure on -- told after it by the `ZLIB::ZLIB` OpenSSL's targets link -- and its files are inputs even with
  compression off; zlib's entries are searched again around qb's OpenSSL search -- quietly, said once a search looked:
  FindOpenSSL's, or qb's own with compression on -- and with compression off a zlib it linked, lost and found nowhere
  else, stops the configure, naming it and the ways out (another zlib, `QB_WITH_SSL=OFF`, or another OpenSSL with its
  three entries removed from the cache: `OPENSSL_ROOT_DIR` alone keeps them), where the generate would fail on that
  `ZLIB::ZLIB` naming neither; zlib's own stop adds `QB_WITH_SSL=OFF` to `QB_WITH_COMPRESSION=OFF` there, and counts a
  zlib OpenSSL's search found as had. A path set by hand that both searches look at is said once. libngtcp2's own search
  (`FindNgtcp2.cmake`, which an installed qb ships) follows the same two rules: its include entries are gone when their
  headers are, and a libngtcp2 this build directory never found -- its headers and core library without the crypto
  helper -- stops nothing once removed (a build directory QB-1185's module configured had one when its five entries were
  each recorded or set); a libngtcp2 lost stops the configure only where this build's QUIC linked it (`_QB_HAD_QUIC`),
  or in a build directory QB-1185's code configured, which recorded nothing of it -- one QUIC was off for, two OpenSSL
  majors, is no loss -- and its core library and headers are inputs of the configure off Windows, like its crypto
  helper. `qb-io-test-unit-found-libraries` drives the four searches on planted libraries through a languageless fixture
  -- each found, an input, its include directory not; with Ninja and Unix Makefiles, each moved elsewhere and found
  there, each removed and stopped on until it is back, one of brotli's three libraries named alone among those found
  again, a path set by hand kept and no input, a package never had stopping nothing, Argon2 and zlib turned off by
  `CMAKE_DISABLE_FIND_PACKAGE_<Package>` after a loss, zlib's debug library, its `ZLIB_LIBRARY` override, the fetch
  fallback (not in an installable build) and a parent's `ZLIB::ZLIB`, which qb then links; and, where pkg-config is
  found, Homebrew-shaped kegs found again only through pkg-config and a static OpenSSL's zlib lost, turned off at once,
  and with compression off an input and, lost, stopped on; one static by itself (no `OPENSSL_USE_STATIC_LIBS`) whose
  zlib is recorded and an input from the first configure, its debug library alone lost stopping nothing, the remedy
  named working, a configure that found no OpenSSL then one that finds it again stopping on the zlib still lost, a
  parent's `ZLIB::ZLIB` then stopping nothing, compression turned on by the configure that sees that zlib lost stopping
  on it, and that loss seen as the OpenSSL starts linking zlib stopping, or as it stops, saying nothing (each skipped,
  and said, where this CMake's FindOpenSSL searches no zlib); zlib around a shared OpenSSL with compression off
  forgotten quietly, a path set there by hand not recorded, and OpenSSL and zlib lost at once, compression on, only
  OpenSSL said -- or Argon2, whose stop comes before zlib's search; a hand-set path said once -- and re-derives what the configure that registered it did: each package
  searched (its feature on, its search not turned off) went through its wrapper, each path its search produced recorded,
  each file found an input. `qb-io-test-unit-quic-openssl-verdict` adds OpenSSL's headers removed from a shared prefix,
  of an OpenSSL had and of one never had, an OpenSSL and a libngtcp2 never found however many configures saw their
  libraries, OpenSSL turned off after a loss, libngtcp2's headers removed from a shared prefix and its core library
  removed alone (each re-running the configure at the next build), libngtcp2's `ngtcp2.h` alone removed, a libngtcp2
  library set by hand rebuilt (no input), a libngtcp2 QUIC was off for removed (FindNgtcp2's own `Ngtcp2_VANISHED` still
  naming it, as a consumer of an installed qb reads it, and naming nothing of one never had), a parent project's
  FindNgtcp2 that defines the readings, the module run twice as an installed qb's config runs it (an include directory
  kept as given said once), build directories QB-1185's code configured (simulated: the record of what was had removed),
  one with an include directory set by hand, and, on macOS, an OpenSSL framework. On a real qb tree over copied kegs
  (argon2, brotli, zlib in Cellar paths, zstd through `opt/`), the upgrade re-ran the configure at `cmake --build`,
  which found the new kegs (zlib, named by a removed `CMAKE_PREFIX_PATH`, in the SDK), linked, and the test binary
  passed; the next build had no configure to run. Limits: a build directory configured before this change has recorded
  nothing, and keeps its paths until one `--fresh`; a consumer of an installed qb runs the Find modules qb ships
  (`FindArgon2.cmake`, `FindZstd.cmake`, `FindBrotli.cmake`) and CMake's `FindZLIB` without any of this, as before.
  Seventeen rounds of independent review, the last finding no code defect; 77 mutants of the change, planted one at a
  time beside a green control, each caught (the lot's battery: 120 of 120). On a real qb tree over copied kegs (argon2,
  brotli and zlib in Cellar paths, zstd through `opt/`), an upgrade with the old kegs removed re-ran the configure at
  `cmake --build`, which found the new kegs, linked, and the test passed; the next build had no configure to run. On a
  CMake whose FindOpenSSL searches no zlib (3.22's, dropped into qb's module directory; 3.24.4's), the cases that need
  it are skipped and said so; one that calls pkg-config found or not (before 3.31) runs the rest, the fixture answering
  that call as the verdict test's does; with CMAKE_SYSTEM_NAME Linux, FindOpenSSL's Threads search no longer stops the
  languageless fixture; an `OPENSSL_ROOT_DIR` exported where the suite runs (FindOpenSSL then searched there alone and
  missed the planted OpenSSL: three cases failed) or a `CMAKE_TOOLCHAIN_FILE` (applied to every fixture build tree: a
  cross one failed both tests) no longer reaches either fixture. Suites as for QB-1190 above.

- **An installed qb searches again, at its consumer, a library an update removed -- Argon2, zlib, zstd, brotli, OpenSSL
  and libngtcp2 -- instead of leaving that consumer's build broken for good (Huly QB-1201).** QB-1192 did this for qb's
  own build directory; the consumer of an installed qb has a build directory of its own, where the generated
  `qbConfig.cmake` ran `find_dependency()` through the Find modules shipped beside it, and CMake's FindZLIB and
  FindOpenSSL, with nothing of the kind. Measured on the base with copied Homebrew kegs (no brew run): a qb built
  against them and installed, a consumer configured and built on it, then each keg upgraded and the old one removed --
  the consumer's `cmake --build` stopped on "'.../Cellar/argon2/1/lib/libargon2.dylib', needed by 'consumer', missing
  and no known rule to make it", and likewise for zstd, brotli, zlib, OpenSSL and libngtcp2; an explicit reconfigure
  failed at generate ('Imported target "qb::core" includes non-existent path'; for OpenSSL, 'The link interface of
  target "Ngtcp2::crypto_ossl" contains: OpenSSL::SSL but the target was not found'). libngtcp2's module did search its
  own entries again (QB-1185), but nothing made its files inputs of the consumer's configure, so the build never re-ran
  it. `cmake/qbFoundLibraries.cmake` is now installed beside `qbConfig.cmake`, always, and `qbConfig.cmake` runs the
  same searches with it around each `find_dependency()`: in the consumer's build directory a path a search found is
  recorded, searched again when its file is gone (pkg-config asked again), and each file a search produced is an input
  of the configure, so the next `cmake --build` re-runs it, finds the new version and links it (not under Xcode, whose
  build checks only the inputs that still exist: there, reconfigure; an OpenSSL found again on another major than the
  one qb was built against makes qb not found, as a fresh configure on it does (QB-1256): the base stopped there
  until `--fresh`); libngtcp2's files its module recorded are inputs there too. A library that build
  directory had, lost and found nowhere else, makes `find_package(qb)` report qb not found -- naming each entry still
  missing and the way out, another copy of the library, its feature being compiled into qb -- as the reason given by the
  package: a consumer that requires qb stops on it, one that asked without `REQUIRED` reads it and its configure goes on
  -- under the name it asked for, `QB` too on a file system that ignores case; OpenSSL's search asks for libssl and
  libcrypto both, so a libssl lost beside a libcrypto found elsewhere is a loss, not an OpenSSL found without the
  library qb links -- unless the consumer made `OpenSSL::SSL` itself, when libcrypto is all qb needs (libssl still
  searched again and an input, for a directory of the project without that target). A path set by hand or by a parent
  project is kept as given and is no input, as in qb's own build for Argon2, zlib, zstd and brotli (qb's own OpenSSL
  search makes OpenSSL's files inputs whoever set them; the consumer's does not, nor libngtcp2's helper set by hand, so
  a superbuild that rebuilds one of those onto another major re-runs nothing), and so is a path a configure with an
  earlier qb cached, which recorded nothing (`--fresh` once has it searched); a library the consumer found before it
  asked for qb -- each imported target qb links of it exists (Brotli::Encoder and Brotli::Decoder, OpenSSL::SSL and
  OpenSSL::Crypto) -- is left as it is, and of a pair it made half of, qb's search runs as for the whole (beside its
  OpenSSL::SSL, needing libcrypto alone); a package never found fails as before; OpenSSL is not searched again on
  Windows, as in qb's own build; libngtcp2's module searches its own entries whenever it runs. zlib is now searched
  before OpenSSL there: FindOpenSSL searches zlib itself for a static OpenSSL that links it (CMake 3.26 and later), and
  the first search decides; from a qb built without compression its entries are searched again around OpenSSL's search,
  quietly, as qb's own configure does -- said and made inputs once OpenSSL is known to link it, recorded either way --
  and that zlib lost and found nowhere else is reported, where the generate would fail on the `ZLIB::ZLIB` OpenSSL
  links, naming neither. A package these searches -- the quiet probes too -- find is left marked for FeatureSummary as
  `find_dependency()` leaves it: a dependency of qb's, unless the project found it itself first; the base's probes
  marked Argon2, zstd, brotli and libngtcp2 the project's own, and `feature_summary()` listed them so. zlib beside a
  static OpenSSL stays marked the project's own, as before: FindOpenSSL's own search of it marks it so. Where the
  project made the imported target qb links itself, the quiet probe still runs before `find_dependency()`, as it did
  before. The module path is saved where it was, just before qb puts its own directory there (a package's own files may
  change it before), and is restored on every path this file decides, a reported loss included; the searches' variables
  are unset before each `find_dependency()` that follows one, at the end and on a reported loss (a failing
  `find_dependency()` still leaves `_IMPORT_PREFIX`, and the saved module path once it is saved -- Argon2, libngtcp2,
  zstd, brotli --, as before). To serve both build directories, `qbFoundLibraries.cmake` prints through
  `message(STATUS "[qb] ...")` rather than qb's own helper (the same output), `_qb_find_again()` takes `REPORT <var>`
  and `_qb_stop_if_gone()` an out variable, which receive the text that stops qb's own configure. Every installed
  `qbConfig.cmake` also carried `configure_package_config_file()`'s init block twice -- a comment named its token, which
  was expanded too (harmless, the same values); the comment no longer does. The install docs now name `FindZstd.cmake`
  and `FindBrotli.cmake` among the modules installed, which QB-79 added and they left out. Proved on macOS (CMake
  4.4.5): red on the base for each of the six packages, on a real install over copied kegs;
  `qb-io-test-unit-found-libraries` right at 101 configures and 104 builds (Ninja and Unix Makefiles); 56 mutants of the
  template, the helpers and the test, planted in a copy after a green control: 55 caught, the survivor equivalent;
  twelve independent review rounds on pristine snapshots, each fix reviewed in the next, the residuals filed (QB-1250 to
  QB-1253, QB-1256, QB-1258, QB-1261); qb standalone Release 263 registered / 263 executed / 0 skipped, QUIC on; the
  superproject's release build contracts 11 / 11 / 0.

- **qb's test certificates are made by the openssl command of the OpenSSL qb found, not by whichever is first on PATH
  (Huly QB-1175).** The generator took `find_program(openssl)`: on the Mac where QB-1175 was found, qb built against
  openssl@4 4.1.0 while the command on PATH was openssl@3's 3.5.9 (and `/usr/bin/openssl` is LibreSSL 3.3.6), and the
  configure said "SSL certificate generation enabled (OpenSSL OpenSSL 3.5.9 ...)". `_qb_openssl_command()`
  (`cmake/qbOpenSSL.cmake`) takes an `OPENSSL_EXECUTABLE` already set -- by hand, as qb's CI lanes pass it, by a parent
  project's variable, or by a `find_program()` -- as given, as `find_program()` did (an empty one makes no certificates,
  `NOTFOUND` is none); else the first that makes a certificate here (a `req -x509` run, the core of the generator's:
  answering `version` proves less, an OpenSSL without its `openssl.cnf` answers it and then fails `req`) of the one in
  the `bin` directory beside the found OpenSSL's include directory, the default search's, and PATH's. A search given
  that directory as a hint still puts `CMAKE_PREFIX_PATH` and `CMAKE_PROGRAM_PATH` first:
  `-DCMAKE_PREFIX_PATH=/opt/homebrew` gave openssl@3's again. Cross-compiling, the found OpenSSL's command is the
  target's and is not tried, the default search is not re-rooted into the target's root, whatever
  `CMAKE_FIND_ROOT_PATH_MODE_PROGRAM` says, and a target's binary it finds under `CMAKE_PREFIX_PATH` is taken only if it
  makes a certificate here (it does not run, unless this host can run it), PATH's coming next. Searched at every
  configure, so that it follows qb onto another OpenSSL; when none makes a certificate, the generation is skipped, as
  when none was found. Who set the cache entry cannot be told -- `find_program()` gives the one it keeps its own help
  string, whoever named it -- so an entry with that help string is taken and said once: if the old generator left it, it
  holds that configure's search (`CMAKE_PREFIX_PATH`'s and `CMAKE_PROGRAM_PATH`'s before PATH's), and `-U
  OPENSSL_EXECUTABLE` lets qb choose. qb keeps its own choice as that cache entry, under a help string of its own, where
  there is no other entry (another's NOTFOUND one included) -- empty when none makes a certificate, which
  `find_program()` keeps where a NOTFOUND one would have it search: a `find_program(OPENSSL_EXECUTABLE)` run after qb in
  the same build takes it, as it took the old generator's, and the next configure, finding the value qb wrote, chooses
  again; edited in place (ccmake, cmake-gui, `CMakeCache.txt`, which keep the help string), it is a command named. The
  configure names the command it uses. `qb-io-test-unit-quic-openssl-verdict` pins each choice on planted prefixes --
  the prefix's command over PATH's and a `CMAKE_PREFIX_PATH` one; the default search's (the `CMAKE_PREFIX_PATH` one)
  once the prefix's does not run, PATH's once there is none, and PATH's when the prefix's cannot make a certificate or
  is gone; the new prefix's once qb moves onto another OpenSSL; PATH's when cross-compiling, even where the target's
  root holds one or `CMAKE_PREFIX_PATH` one that does not run here; a hand-named command (PATH's included), a parent's
  variable and a parent's `find_program()` (over a command named by hand too) as given; an older configure's
  `find_program()` entry taken and said once, `-U OPENSSL_EXECUTABLE` then letting qb choose; a consumer's later
  `find_program()` taking qb's choice at every configure, and its empty one when none makes a certificate; a parent's
  NOTFOUND entry left to it; an in-place edit named; an empty value as no command, `NOTFOUND` searched -- and
  `qb-io-test-unit-openssl-command` makes the choice again on the host, from what the configure chose it from
  (`OPENSSL_EXECUTABLE` and its cache entry as they were, qb's help string, the include directory, the default search's
  and PATH's results), running each candidate's `req` itself, and checks the command used, that the generator runs it,
  and that it runs -- registered whether a command was chosen or none. Eight rounds of independent review, the last
  finding no defect; 23 mutants of the chooser, planted one at a time beside a green control, each caught. On macOS
  arm64 with openssl@4 4.1.0, openssl@3 3.5.9 first on PATH and LibreSSL 3.3.6 at /usr/bin: the configure now says "SSL
  certificate generation enabled (OpenSSL 4.1.0 ..., /opt/homebrew/opt/openssl@4/bin/openssl)",
  `qb-io-test-unit-openssl-command` passes, and the suites as for QB-1190 above pass with certificates that command
  made.

- **qb and its TLS and QUIC tests build and pass against OpenSSL 4.1 (Huly QB-1178).** OpenSSL 4.1.0 no longer matches
  a host name against the subject `commonName` by default (RFC 9525): a certificate with no `subjectAltName` of the
  type checked used to be matched on its CN, and is now refused for its name. The flag
  `X509_CHECK_FLAG_ALWAYS_CHECK_SUBJECT` makes the check read the CN again, and more widely than the old fallback did
  -- whether or not the certificate carries a SAN -- and qb does not set it. qb's test certificates named their host
  in the CN only: the committed `tests/io/system/resources/ssl` pair and every leaf `qb::io::test::generated_identity`
  issues. On a host with OpenSSL 4.1 the positive hostname cases of `qb-io-test-system-ssl-socket-loopback`,
  `-tls-peer-verification` and `-quic-handshake` failed -- their positive controls reported the trust setup broken, as
  they should; nothing was accepted that should not be. The committed certificate is reissued from the same key with
  `subjectAltName = DNS:localhost, IP:127.0.0.1, IP:::1`, valid from 2026-01-01 (a host whose clock runs behind does
  not see it as not yet valid) to 2046-01-01; a generated leaf names its CN in a `subjectAltName` too; two cases pin
  both through `X509_verify_cert()` with the subject never consulted, so a test certificate without a SAN fails on
  every OpenSSL, not only on 4.1, and a refused name is refused for the name (the chain built), the accepted ones
  proving the signature and the dates. OpenSSL 4.1 also deprecates `ASN1_STRING_length()` and `ASN1_STRING_set()`,
  which `src/qb/io/tcp/ssl/socket.cpp` and one test file called, and `X509_check_host()` / `X509_check_ip_asc()`,
  which the new cases avoid: `src/qb/io/tcp/ssl/socket.cpp` reads an `ASN1_STRING`'s length through
  `ASN1_STRING_get_length()` from 4.1 on and through `ASN1_STRING_length()` before it, behaviour unchanged, and the
  test reads them through the library's parsers, so qb and its suite build without a deprecation warning against the
  4.1 headers. `readme/3_qb_io/ssl_transport.md` says the SAN is required. An application whose server certificate
  names its host only in the CN is refused by OpenSSL 4.1 clients, whatever framework they use.
- **qb compiles without a warning on arm64 under g++'s optimised builds.** A same-core `reply` copied its event's
  tail behind a test of the event's size, and g++ read the one case it could not exclude -- an event of no bucket,
  which no event is -- as a copy of 2^64 - 24 bytes: `-Wstringop-overflow` on every optimised g++ build of a target
  without SSE2 (qb's CI lane `ubuntu-arm64-gcc-cxx20-release`). That path holds exactly one bucket, so the copy is
  now that bucket's constant size with no test, asserted in debug builds. x86-64 builds are unchanged, instruction
  for instruction.

- **A wake delivered after the thread's loop is destroyed no longer rebuilds a scheduler inside the destroyed
  listener (a regression of 3.3.0, Huly QB-1246).** A `channel` with static storage and a parked waiter is closed by
  its destructor after the main thread's `listener::current`. Its wake found no scheduler bound and, since 3.3.0
  (QB-271), bound the listener's: `coro_scheduler()` on a destroyed object, a scheduler built there and bound as the
  thread's current one, the frame queued in it for ever. 3.2.1 dropped that wake. It is dropped again, on the
  thread's record, and so is every hand-over made there.
- **A coroutine frame, an io object or a raw watcher destroyed after its loop no longer stops its watcher on freed
  memory (Huly QB-1246).** A `task` with static storage parked on `sleep()`, `wait_readable()`, `recv_for()`,
  `send_for()`, `coro_with_timeout()`, `when_any()`, `when_all()`, `make_cancellable()` or `with_deadline()` was
  destroyed after the main thread's listener: a heap-use-after-free in `ev_timer_stop` or `ev_io_stop` under
  AddressSanitizer, SIGSEGV at exit in a g++ Release build for the socket wait, an access violation at exit on
  Windows for the timeout. So was a frame parked on a temporary `listener`'s loop and destroyed after that
  listener. The loop detaches its watchers when it is destroyed, and the timeout awaiters stop their timer on the
  loop they armed instead of asking the listener for it.
- **A closure that posts or defers again from its own destructor no longer keeps a thread from exiting (Huly
  QB-1246).** `clear()` destroyed the loop-owned handlers while any was registered, and dropped the deferred
  callbacks while any was queued: a callback whose closure's destructor posted another `async::callback`, or
  deferred again, kept either loop running for ever -- at `clear()`, and at the thread's exit. The owners it
  destroys are budgeted (sixteen times what was registered when the drain began) and the deferred drop takes sixteen
  turns; past them a handler is detached with its owner left alive, and a deferred callback is given up, never run.
  A coroutine that never ran and whose parameter's destructor spawns another one is bounded the same way by the
  scheduler's passes, and a `reset_coro_scheduler()` called from inside the teardown it runs does nothing, where it
  freed the scheduler under its own destructor.
- **The select backend passes no null pointer to `memcpy` while no descriptor is watched (Huly QB-1246).**
  UndefinedBehaviorSanitizer stopped every program at its first loop pass under `QB_EV_BACKEND=select`
  (`ev_select.c`). qb's per-backend lane runs epoll and io_uring, so no lane saw it.
- **`listener::reset_coro_scheduler()` asked from one of the scheduler's own coroutines does nothing and says so (Huly
  QB-1246).** Called from a coroutine body its scheduler's drain resumed, it deleted the scheduler under its own
  `run_ready()`, which went on reading it: a heap-use-after-free, in every release that has the function. Called from
  a coroutine qb-core resumed inline -- an `ask` continuation, an actor's `onInit()` -- it abandoned every coroutine
  the scheduler owned, its own root included. It now leaves the scheduler in place and prints one line on stderr
  (`listener::reset_coro_scheduler() was asked from inside one of its scheduler's own coroutines ... IGNORED`); reset
  it once the coroutine has returned. Asked from a coroutine local's destructor while `recycle_coro_scheduler()` --
  the end of a `VirtualCore` -- was destroying that coroutine, it freed the scheduler under its own `recycle()`; it
  does nothing there either, silently, as it already did inside a reset. `~listener` still ends its scheduler whatever
  is executing, which is how `exit()` in a coroutine body abandons. Witnesses:
  `qb-io-test-unit-scheduler-teardown-orders`, a child process for the first and in process for the recycle.
- **The line of an abandoned scheduler is written straight to stderr (Huly QB-1246).** It went through
  `qb::io::cerr()`, whose mutex has static storage, then `std::cerr`; since this train the line is printed above all
  among the destructors of the objects with static storage -- a scheduler destroyed after its thread's loop -- where
  neither is sure to be there any more. It is one preformatted line written with `fputs`, in every order, as the
  named stop is: no lock of qb's, no C++ stream, no allocation. A program that swapped `std::cerr`'s buffer no longer captures
  that line; the process's stderr carries it.
- **The Linux CI installer adds apt.llvm.org's repository itself, with the archive key it ships, and rides out a host
  that does not answer (Huly QB-1283).** `scripts/ci-install-linux-dependencies.sh` ran apt.llvm.org's `llvm.sh`,
  fetched unpinned and run as root, whose check of its repository -- a `wget --method=HEAD --timeout=15 --tries=3` --
  reports any failure as "Distribution ... is not supported" (exit 2): on 2026-12-04 a job of qb's `cmake` run died
  there, the HEAD failed once after 15 s and was not made again -- wget makes a connection or a read that timed out
  again, so a name lookup or a TLS handshake did not complete, the runner's resolver or apt.llvm.org --, on a release
  whose same check had answered in 38 ms on 2026-11-13. The script now writes the source itself, with `signed-by` --
  the key trusted for that source alone, where `llvm.sh` trusted it for every source. The key is not fetched:
  `scripts/llvm-snapshot.gpg.key` is apt.llvm.org's archive key as apt.llvm.org served it on 2026-11-13, dearmored
  only when gpg reads exactly one primary key in it, of the fingerprint apt.llvm.org publishes
  (`6084F3CF814B57C1CF12EFD515CF4D18AF4F7421`), valid -- not expired, not revoked, able to sign; a second key in the
  file would be trusted beside it. The entry is `zz-apt.llvm.org.list`, read after the host's lists: apt reads
  `sources.list`, then `sources.list.d`'s `*.list` and `*.sources` in one name order. apt fetches the source's index
  with its own retries, and what it printed decides. A refusal is told at once, with apt's line: a suite the host does
  not publish ("does not have a Release file", or "no longer has a Release file" where an earlier fetch left the
  suite's lists: apt 2.8.4, measured), a 4xx other than 408 and 429 on the suite's InRelease or Release, apt refusing
  the source's entries together ("Conflicting values set for option Signed-By"). So is a key error -- gpgv's `W: GPG
  error` (NO_PUBKEY, EXPKEYSIG), sqv's `W: OpenPGP signature verification failed`, the same in the `W:` lines alone
  with which apt exits 0 when an earlier fetch left the suite's index (apt 2.8.4, measured: the old index would have
  been installed from) --, whose error names the keyring that did not verify: `llvm-snapshot.gpg.key` and the pin,
  which move together, or the host's. A suite served with no signature at all -- an InRelease or a Release "not
  signed", "no longer signed" with the suite's lists there, a `Release.gpg` answered 404 or 5xx alike (measured) -- is
  no key error: asked again, as a suite being published, the last attempt saying "the suite was served unsigned".
  Every other failure is asked again, three fetches at most, 10 s then 20 s apart, apt's line its
  status and the third naming the host and the URL: an index whose size or hash is not the one the InRelease gives
  (a suite being published again: "Mirror sync in progress?"), a Release not valid yet, a 5xx -- `E: Failed to fetch
  ... 503` when the host sent no body, `W: Failed to fetch` and exit 0 when it sent one and apt retried it itself, a
  408 or 429 the same --, a fetch nothing answered, apt's lock, a time-out. A package is installed only when its
  candidate is the suite's of the source -- under a URI apt keys as the script's: the access method and any user
  dropped and the port read as C's `atoi` reads it, so `http://` and `https://` of the suite, and a `:` or `:0` after
  its host, are one source to apt, a host in capitals, an explicit port (`:0443` is `:443`, and so is a one-line
  `:%20443`, its white space skipped as `atoi` skips it) or a path spelled `//<codename>/` or `/<codename>/./` another
  (the access method and the capitals measured on apt 2.8.4, the port and the path on apt 3.0.3) --, never a higher
  version of it from elsewhere nor the suite under another source. A host that lists the source already -- an entry of
  the suite whose URI apt keys as the script's -- is read BEFORE apt's general update reads it, which would end any
  error of the suite in three generic attempts ("apt-get update failed three times", no keyring named: the hosted
  ubuntu-24.04, measured): its entries are read as apt reads them, byte by byte whatever the caller's locale (the awk
  models run under `LC_ALL=C`: macOS's awk under a UTF-8 `LC_CTYPE`, which Python sets for its children, stopped the
  step on `deb http://ok.invalid/ x/<U+3000> main` with "towc: multibyte conversion failure", exit 2: measured; a file
  the reader fails on refuses the step by name) -- the files of `sources.list.d` whose names apt reads (ASCII letters,
  digits, `_`, `-`, `:` and `.`), a stanza disabled by any non-empty `Enabled:` value apt's StringToBool reads as false
  (`no`, `false`, `off`, `0`, `0b0`, `disable`, `without`: measured; an empty one keeps it), a one-line entry's words
  decoded as apt decodes them (`%XX`, and `"` dropped: `https://apt.llvm.org/%6Eoble/` and `[tru%73ted=yes]` are the
  source and `trusted=yes` to apt; a `%00` kept as a NUL in the word, which goes on: `[tru%00sted=yes]` is an option apt
  does not know, `[trusted=yes%00x]` is `trusted=yes`; measured on apt 3.0.3; a word that decodes to a line feed, or to
  any octet below `!`, stays one field of the script's own lines, where a decoded line feed once split a refused line in
  two and read the second as an entry of the host), a one-line file apt refuses whole -- at the first line it refuses: a
  type it does not know or a type alone, an option it refuses, no URI, no suite, a URI with no `:`, no component, a
  component after a flat suite, each measured -- holding no entry the script reads, an error at once naming the file,
  that line and apt's words when it names no host (neither apt-get nor apt-cache reads the host's sources until it is
  mended: before, a warning, then the general update's three generic attempts ending on "The list of sources could not
  be read") --; an entry of the suite, in a spelling of its URI or of its suite the script reads -- one apt keys as
  another source and whose index it requests at the URI, `dists/` and the suite joined, as written, which a server that
  normalises the path serves as the suite's (`//<codename>/`, `/<codename>/./`, a deb822 `%XX`, a path split across the
  URI and the suite such as `https://apt.llvm.org/ ../<codename>/dists/<suite>`: measured on apt 3.0.3) included; a flat
  one whose joined Release URL is the source's own (`https://apt.llvm.org/ <codename>/dists/<suite>/`,
  `https://apt.llvm.org/<codename>/dists/ <suite>/`) is the source to apt -- measured on apt 2.8.4: two keyrings of it
  refused together -- and is judged as the source, its keyring against the pin, never reused (it lists no
  `<suite>/main`): the script's entry carries its keyring --, that the host trusts unverified (`trusted=yes`, `Trusted:
  yes`: with no lists of the suite there apt takes its index unverified -- with them it keeps the old index against a
  re-signed one and refuses an unsigned Release --, and it refuses the script's entry beside it, "Conflicting values set
  for option Trusted", measured), that weakens its verification (`allow-insecure`, `allow-weak`,
  `allow-downgrade-to-insecure`, either form -- apt 2.8.4 reads the one-line options and none of the deb822 fields,
  measured; the fields are refused all the same, the message saying so: an apt that reads them would take what the pin
  refuses), or, of the source, whose `Signed-By` is not one keyring path or an inline key (a fingerprint, a list) is
  refused by name before any network; so is an entry, of any suite, whose URI holds the host's name before its path (its
  scheme, user and authority) while the script reads another host in it -- the host in brackets (`deb [trusted=yes]
  https://[apt.llvm.org]//<codename>/ <suite> main` passed unjudged beside the script's entry), a URI with no `//`, a
  `/` in brackets in the user part --, whatever its options or its keyring: that rule closes the class, the script
  modelling no further spelling, and another repository whose URI does not hold the name there (a mirror, its path
  holding the name or not; an address) stays outside it, verified by its own key; and so is the line naming the host, of
  any suite, that apt refuses a one-line file at (an option it refuses -- unparsable, too short, not assignment:
  `[trusted]`, which the script read as `trusted=no`; no key, no value --, no URI, no suite, a URI with no `:`, no
  component, a component after a flat suite, a type it does not know or a type alone: each measured on apt 3.0.3); a
  `trusted=no` on the source's entries is carried by the script's own (apt reads one value of Trusted for a source, and
  refuses two that differ), one beside an entry with none refused by name; each keyring its entries name is read by gpg
  with no network -- where gpg comes only with the base packages, then, before anything of the suite is installed -- and
  one of any other key, of none gpg reads or whose pinned key is no longer valid is refused at once, the file, its line
  and the fingerprints named against the pin; then the suite's index is fetched through a copy of the host's entries,
  every failure told by its class. The script's own list of an earlier run is set aside before the general update reads
  it, whatever the profile asks: its bytes are dropped when the step writes the source anew; it is dropped, said, when
  it is an entry of the source and the step reused a host's entry of that source, the reuse proven (the suite fetched
  through it before the general update, and every package's candidate the suite's of the source after it), whatever
  fails after that, the packages' own install -- a second entry of the source, which apt refuses at the host's next
  update when the keyrings differ --; it is put back as it was on every other path (a failure before such a reuse, a
  profile without clang, an earlier list of another suite). The script writes its list 0644 whatever the caller's umask.
  A `deb` entry `signed-by` a keyring of the pinned key alone is reused, nothing written beside it and the host's file
  never touched: the organisation's own runners ship one (`/etc/apt/sources.list.d/llvm-22.list`), apt refuses a second
  entry of a source under another keyring -- it compares keyrings by path, across `deb` and `deb-src` --, and every lane
  that installed clang there failed on it; an inline key is copied 0644 into a root-owned 0755 directory, for apt's
  verifier runs as `_apt` and reads no key in the step's own 0700 one (a NO_PUBKEY, measured). One with no `signed-by`
  (`llvm.sh`'s own line, which the host's global keys verify) is named in a warning: beside the script's entry, read
  after it, the source is verified by the pin -- apt 2.8.4 refuses the pair only when the entry with no `signed-by` is
  read second (measured), apt 3.0 never --; a host listing the suite `deb-src` only gets the script's entry under that
  entry's keyring; another suite of apt.llvm.org is no conflict. apt's general update is asked three times at most, 15 s
  then 30 s apart, never a pause after the third, apt's last `E:` line in each warning and in its error. A failure
  removes the script's source again, the earlier run's list put back unless it is an entry of the source whose host
  entry the step had reused, the reuse proven. It installs what `llvm.sh` installed -- clang, lldb, lld and clangd of
  `LLVM_VERSION` -- and clang-format when asked; the version is a released branch's (the snapshot's suite carries no
  number). `scripts/test-ci-linux-dependencies.py` holds each of these against a stubbed apt, sudo and network, in the
  `cmake` workflow. Every Linux lane of qb, the three modules, qb-examples and the superproject that installs clang or
  clang-format goes through it.

### Documentation

- **`qb::io::transport::udp::read()` documented `0` as "the read would block".** `0` is a datagram of no octets, whose
  sender still becomes the reply target; a read that would block answers a negative value, told apart by the system
  error as for any socket. The code was right and is unchanged.
- **`scripts/check-changelog.py`: every paragraph of `[Unreleased]` ends its sentence, and no headline is cut off or
  written twice (Huly QB-1221).** qbm-http's `[Unreleased]` carried for four days an entry cut off on "(the", left
  beside the rewrite that replaced it, and every guard passed it. The script, shared by the four repositories and run
  by each `doc-lint.sh`, reads the section's entries and headlines as the superproject's release gate reads them to
  write the release body. A paragraph ends at a blank line, a heading, a table, a block quote, a line an HTML comment
  opens or a list item, so an entry cut short and followed at once by the next one is caught too; a comment closed
  on its line set aside, it must end on a stop, on a `:` before what it introduces, or on a `;` that another item of
  its indented list follows. A comment that opens a line and closes nowhere in the section, which hides the rest of
  the file, is a finding. Every entry opens on `- ` and a headline that closes every bracket and its bold where it
  should, no text stands before a section's first entry, and no two headlines are the same. The shapes that end
  otherwise were listed from every section of the six CHANGELOGs: a table row, a link reference definition, a
  thematic break, a fenced code block (and a line of HTML tags and of elements that hold text but no tag, or of
  closed comments, which none of them holds). The six `[Unreleased]` sections pass; qbm-http's cut-off state
  (`e57ec4e^`) fails, at the cut.
- **`scripts/cite-check.py` reads two citation shapes it skipped: a range a line opens with after a citation that
  ended the line before on a comma, and a range after a label inside the backticks of its citation (Huly QB-1209,
  QB-1222).** `see src/context.h:92-111,` then `244-334, here.` on the next line, and `` `http.h:690-693 (Reply),
  829-837` ``: the second range of each was read by no guard and moved by no citation sweep. The script, shared by
  the four repositories, now checks both as it checks the first -- in range, not on a blank line -- and reads them
  exactly as the superproject's sweep moves them, which its self-test runs this script against, every such range of
  a fixture both ways. Each follows only a `path.ext:N` citation whose path opens with a letter or `_` and whose
  comma list both read whole, and each of its ranges stands alone; what only looks like one stays prose: a numbered list item
  after the comma (`9. item`), a time, a version, a fraction or a word that opens with a number (`12:30`, `3.2`, `3/4`,
  `64-bit`, `30_seconds`), a range after `:N` or `/N`, a label outside the backticks. None of the four books holds
  either shape today.
- **The digest members' Doxygen says what they return: raw bytes, not hex (Huly QB-1148).** `md5`, `sha1`,
  `sha256` and `sha512`, in their string and stream forms, and `evp` said "as a hexadecimal string" while each
  returns the digest's bytes in a `std::string` -- 32 for SHA-256, not 64 characters. `to_hex_string` encodes
  them, uppercase by default. The qb-io book already said the comment was wrong; the comment now agrees with it.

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
