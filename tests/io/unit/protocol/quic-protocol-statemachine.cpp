/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/protocol/quic-protocol-statemachine.cpp
 * @brief In-process QUIC session protocol + io_handler state machine — pure unit, no socket, no loop.
 *
 * These cases exercise the QUIC *stream-session* layer entirely in memory: a `use<>::quic::session`
 * object (carrying a `qb::protocol::text::command` / `binary16` framing protocol, or none) is fed bytes
 * via `append()` and driven with `process()`, and an `async::quic::io_handler` is fed synthetic
 * `event::stream_data` events via `feed_stream_data` / drained via `drain_stream_output`. NO real
 * socket, NO event loop, NO `QB_HAS_QUIC` — they are deterministic and parallel. They were lifted out of
 * the misnamed `system/test-session-text.cpp` (where they masqueraded as `Session, *_OVER_QUIC` network
 * tests); the live loopback QUIC half stays in `system/quic/quic-handshake.cpp`.
 *
 * What is proven (the protocol + buffer + flow-control + session-keying contracts):
 *   - incremental framing: a `binary16` length prefix alone parses to "no message yet", the payload
 *     completes it, and `pendingRead()` empties.
 *   - protocol switch mid-stream: a text "SWITCH\n" flips the session to `binary16`, after which a binary
 *     frame is decoded by the new protocol.
 *   - `close_after_deliver()`: input is flushed, output is *retained*, and the protocol is disabled
 *     (`protocol()->ok() == false`).
 *   - a protocol-less raw session keeps pending input and emits a `pending_read` event with the byte count.
 *   - read/write buffer caps: an oversize `append` / `publish` is rejected and sets
 *     `disconnection_reason() == buffer_overflow`.
 *   - drain accounting: `drain_stream_output` reports the written bytes, resets the output pipe, and bumps
 *     `bytes_written()`; a re-entrant append during drain preserves FIFO chunk ordering.
 *   - io_handler keying: sessions are keyed by (connection_id, stream_id); `clearSessions(conn)` and
 *     `session.dispose()` remove only the matching connection's streams; flow credit is returned only
 *     after the protocol consumes a full frame (partial input grants zero credit).
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (the "License");
 * You may obtain a copy of the License at
 *
 *         http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 * @ingroup Tests
 */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/async/quic.h>
#include <qb/io/protocol/text.h>

#if defined(_WIN32)
#include <winsock2.h>
#else
#include <arpa/inet.h>
#endif

using namespace qb::io;

namespace {

// The application feeds the session directly, without the registry's keep-alive. The last external
// owner goes away in the first handler. The same process() must still deliver the second frame.
struct SessionHost {};
template <typename S>
using Standalone = typename use<S>::quic::session;
template <typename S>
using Hosted = async::quic::client<S, SessionHost>;

template <template <typename> class Base>
struct OwnedStream : Base<OwnedStream<Base>> {
    using Base<OwnedStream<Base>>::Base;
    using Protocol                          = qb::protocol::text::command<OwnedStream>;
    std::shared_ptr<OwnedStream> *owner     = nullptr;
    std::string                  *delivered = nullptr;

    std::shared_ptr<OwnedStream>
    shared() const {
        return *owner;
    }
    void
    on(typename Protocol::message &&message) {
        delivered->append(message.text);
        owner->reset();
    }
};

template <template <typename> class Base, typename... Args>
void
check_dispatch_lifetime(Args &...args) {
    std::string delivered;
    auto        owner                         = std::make_shared<OwnedStream<Base>>(args..., std::uint64_t{4});
    owner->owner                              = &owner;
    owner->delivered                          = &delivered;
    std::weak_ptr<OwnedStream<Base>> lifetime = owner;
    ASSERT_TRUE(owner->append("first\nsecond\n"));
    EXPECT_TRUE(owner->process());
    EXPECT_EQ(delivered, "firstsecond");
    EXPECT_TRUE(lifetime.expired());
}

TEST(QuicProtocolStateMachine, StandaloneKeepsOwnerDuringDispatch) {
    check_dispatch_lifetime<Standalone>();
}

TEST(QuicProtocolStateMachine, HostedKeepsOwnerDuringDispatch) {
    SessionHost host;
    check_dispatch_lifetime<Hosted>(host);
}

TEST(QuicProtocolStateMachine, SessionBaseKeepsOwnerDuringDispatch) {
    check_dispatch_lifetime<async::quic::detail::session_base>();
}

struct InheritedOwner {
    std::shared_ptr<InheritedOwner> *owner = nullptr;
    std::shared_ptr<InheritedOwner>
    shared() const {
        return *owner;
    }
};

struct InheritedQuicStream
    : Standalone<InheritedQuicStream>
    , InheritedOwner {
    using client::client;
    using Protocol                                  = qb::protocol::text::command<InheritedQuicStream>;
    std::shared_ptr<InheritedQuicStream> *external  = nullptr;
    std::string                          *delivered = nullptr;
    void
    on(Protocol::message &&message) {
        delivered->append(message.text);
        external->reset();
        owner->reset();
    }
};

TEST(QuicProtocolStateMachine, InheritedOwnerKeepsOwnerDuringDispatch) {
    std::string                     delivered;
    auto                            external    = std::make_shared<InheritedQuicStream>(std::uint64_t{4});
    std::shared_ptr<InheritedOwner> inherited   = external;
    external->external                          = &external;
    external->owner                             = &inherited;
    external->delivered                         = &delivered;
    std::weak_ptr<InheritedQuicStream> lifetime = external;
    ASSERT_TRUE(external->append("first\nsecond\n"));
    EXPECT_TRUE(external->process());
    EXPECT_EQ(delivered, "firstsecond");
    EXPECT_TRUE(lifetime.expired());
}

template <bool Alias>
struct EnclosingExchange;

template <bool Alias>
struct MemberOwnedStream : Standalone<MemberOwnedStream<Alias>> {
    using Base     = Standalone<MemberOwnedStream<Alias>>;
    using Protocol = qb::protocol::text::command<MemberOwnedStream<Alias>>;
    using Base::Base;
    std::shared_ptr<EnclosingExchange<Alias>> *owner        = nullptr;
    std::string                               *delivered    = nullptr;
    unsigned                                  *shared_calls = nullptr;

    auto shared();
    void
    on(typename Protocol::message &&message) {
        delivered->append(message.text);
        owner->reset();
    }
};

template <bool Alias>
struct EnclosingExchange {
    MemberOwnedStream<Alias> session{std::uint64_t{4}};
    std::string              name = "alias target";
};

template <bool Alias>
auto
MemberOwnedStream<Alias>::shared() {
    ++*shared_calls;
    if constexpr (Alias)
        return std::shared_ptr<std::string>{*owner, &(*owner)->name};
    else
        return *owner;
}

template <bool Alias>
void
check_enclosing_owner() {
    std::string delivered;
    unsigned    shared_calls                         = 0;
    auto        owner                                = std::make_shared<EnclosingExchange<Alias>>();
    owner->session.owner                             = &owner;
    owner->session.delivered                         = &delivered;
    owner->session.shared_calls                      = &shared_calls;
    std::weak_ptr<EnclosingExchange<Alias>> lifetime = owner;
    auto                                   *session  = &owner->session;
    ASSERT_TRUE(session->append("first\nsecond\n"));
    EXPECT_TRUE(session->process());
    EXPECT_EQ(delivered, "firstsecond");
    EXPECT_EQ(shared_calls, 1u);
    EXPECT_TRUE(lifetime.expired());
}

TEST(QuicProtocolStateMachine, EnclosingOwnerKeepsMemberSessionDuringDispatch) {
    check_enclosing_owner<false>();
}

TEST(QuicProtocolStateMachine, AliasedEnclosingOwnerKeepsMemberSessionDuringDispatch) {
    check_enclosing_owner<true>();
}

struct UnrelatedShare : use<UnrelatedShare>::quic::session {
    using client::client;
    using Protocol = qb::protocol::text::command<UnrelatedShare>;
    std::shared_ptr<int>
    shared() {
        ++shared_calls;
        return unrelated;
    }
    void
    on(Protocol::message &&) {
        ++messages;
        owners_during_dispatch = unrelated.use_count();
    }
    std::shared_ptr<int> unrelated              = std::make_shared<int>(42);
    long                 owners_during_dispatch = 0;
    unsigned             shared_calls           = 0;
    unsigned             messages               = 0;
};

TEST(QuicProtocolStateMachine, UnrelatedSharedPointerIsHeldThroughOneRead) {
    UnrelatedShare session{std::uint64_t{4}};
    ASSERT_TRUE(session.append("first\nsecond\n"));
    EXPECT_TRUE(session.process());
    EXPECT_EQ(session.messages, 2u);
    EXPECT_EQ(session.shared_calls, 1u);
    EXPECT_EQ(session.owners_during_dispatch, 2);
    EXPECT_EQ(session.unrelated.use_count(), 1);
}

// ---------------------------------------------------------------------------
// Stream-session types under test (one per framing protocol).
// ---------------------------------------------------------------------------

class TextQuicSession : public use<TextQuicSession>::quic::session {
public:
    using Protocol = qb::protocol::text::command<TextQuicSession>;

    std::string last_message;

    explicit TextQuicSession(std::uint64_t stream_id)
        : client(stream_id) {}

    void
    on(Protocol::message &&message) {
        last_message.assign(message.text);
    }
};

class BinaryQuicSession : public use<BinaryQuicSession>::quic::session {
public:
    using Protocol = qb::protocol::text::binary16<BinaryQuicSession>;

    std::string last_message;

    explicit BinaryQuicSession(std::uint64_t stream_id)
        : client(stream_id) {}

    void
    on(Protocol::message &&message) {
        last_message.assign(message.data, message.size);
    }
};

class SwitchQuicSession : public use<SwitchQuicSession>::quic::session {
public:
    using Protocol = qb::protocol::text::command<SwitchQuicSession>;

    std::size_t text_messages   = 0;
    std::size_t binary_messages = 0;
    std::string last_binary;

    explicit SwitchQuicSession(std::uint64_t stream_id)
        : client(stream_id) {}

    void
    on(Protocol::message &&message) {
        ++text_messages;
        if (message.text == "SWITCH")
            this->template switch_protocol<qb::protocol::text::binary16<SwitchQuicSession>>(static_cast<SwitchQuicSession &>(*this));
    }

    void
    on(qb::protocol::text::binary16<SwitchQuicSession>::message &&message) {
        ++binary_messages;
        last_binary.assign(message.data, message.size);
    }
};

/// Closes its stream in the handler of its first message; ends itself past sixteen, which no case sends.
template <template <typename> class Framer>
class ClosingQuicSession : public use<ClosingQuicSession<Framer>>::quic::session {
public:
    using Protocol = Framer<ClosingQuicSession>;

    std::vector<std::string> taken;

    explicit ClosingQuicSession(std::uint64_t stream_id)
        : use<ClosingQuicSession<Framer>>::quic::session(stream_id) {}

    void
    on(typename Protocol::message &&message) {
        taken.emplace_back(message.data, std::min<std::size_t>(message.size, 32u));
        if (taken.size() == 1u)
            this->close();
        else if (taken.size() > 16u)
            this->disconnect();
    }
};

class CloseAfterDeliverQuicSession : public use<CloseAfterDeliverQuicSession>::quic::session {
public:
    using Protocol = qb::protocol::text::command<CloseAfterDeliverQuicSession>;

    explicit CloseAfterDeliverQuicSession(std::uint64_t stream_id)
        : client(stream_id) {}

    void
    on(Protocol::message &&message) {
        *this << message.text << Protocol::end;
        close_after_deliver();
    }
};

class RawQuicSession : public use<RawQuicSession>::quic::session {
public:
    std::size_t pending_read_events = 0;
    std::size_t last_pending_read   = 0;

    explicit RawQuicSession(std::uint64_t stream_id)
        : client(stream_id) {}

    void
    on(async::event::pending_read &&event) {
        ++pending_read_events;
        last_pending_read = event.bytes;
    }
};

// ---------------------------------------------------------------------------
// io_handler probes: a connector-style probe owning TextQuicSession streams and
// a server-owned variant, both exposing feed/drain so a test can drive them
// synchronously with no endpoint behind them.
// ---------------------------------------------------------------------------

class QuicDrainProbe : public async::quic::io_handler<QuicDrainProbe, TextQuicSession> {
public:
    bool
    feed(async::quic::event::stream_data const &event) {
        return feed_stream_data(event);
    }

    bool
    feed_with_credit(async::quic::event::stream_data const &event, std::uint64_t &credited) {
        return feed_stream_data(event, [&credited](std::uint64_t, std::uint64_t, std::uint64_t bytes) { credited += bytes; });
    }

    template <typename Session>
    auto
    drain(Session &session, std::size_t &sent) {
        return drain_stream_output(session,
                                   [&sent](std::uint64_t, std::uint64_t, std::span<const std::byte> data, bool) { sent += data.size(); });
    }

    template <typename Session, typename Send>
    auto
    drain_with(Session &session, Send &&send) {
        return drain_stream_output(session, std::forward<Send>(send));
    }
};

class ServerOwnedQuicProbe;

class ServerOwnedTextQuicSession : public use<ServerOwnedTextQuicSession>::quic::client<ServerOwnedQuicProbe> {
public:
    using Protocol = qb::protocol::text::command<ServerOwnedTextQuicSession>;

    std::string last_message;

    explicit ServerOwnedTextQuicSession(ServerOwnedQuicProbe &server)
        : client(server) {}

    void
    on(Protocol::message &&message) {
        last_message.assign(message.text);
    }
};

class ServerOwnedQuicProbe : public async::quic::io_handler<ServerOwnedQuicProbe, ServerOwnedTextQuicSession> {
public:
    bool
    feed(async::quic::event::stream_data const &event) {
        return feed_stream_data(event);
    }
};

[[nodiscard]] std::string
binary16_length_prefix(std::size_t length) {
    const std::uint16_t len = htons(static_cast<std::uint16_t>(length));
    return std::string(reinterpret_cast<char const *>(&len), sizeof(len));
}

} // namespace

// =============================================================================
// FRAMING — incremental binary16 + protocol switch
// =============================================================================

/**
 * @test A handler that closes its stream is handed nothing more of it.
 * @brief Huly QB-1381. `close()` empties the input the message is in: nothing is taken off it when the handler returns, and
 *        nothing is framed behind the message.
 */
TEST(QuicProtocolStateMachine, AStreamClosedInItsHandlerFramesNothingMore) {
    const auto check = [](auto &session, std::string_view received) {
        ASSERT_TRUE(session.append(received));
        static_cast<void>(session.process());
        EXPECT_EQ(session.taken, std::vector<std::string>{"one"}) << "a message was framed in an input its handler emptied";
        EXPECT_EQ(session.pendingRead(), 0u);
    };
    const std::string                                text(200, 'y');
    ClosingQuicSession<qb::protocol::text::command>  lines{4};
    ClosingQuicSession<qb::protocol::text::binary16> sized{4};
    check(lines, "one\n" + text + "\nthree\n");
    check(sized, std::string("\0\3one\0\xc8", 7) + text + std::string("\0\5three", 7));
}

/**
 * @test binary16 parses a length prefix then a payload across two appends
 * @brief A lone length prefix yields process()==true but no message (incomplete frame); appending the
 *        payload completes it and drains the read buffer.
 */
TEST(QuicProtocolStateMachine, Binary16ParsesLengthThenPayload) {
    BinaryQuicSession session{0};
    const std::string payload = "binary-over-quic";

    session.append(binary16_length_prefix(payload.size()));
    EXPECT_TRUE(session.process());
    EXPECT_TRUE(session.last_message.empty()) << "an incomplete frame must not deliver a message";

    session.append(payload);
    EXPECT_TRUE(session.process());
    EXPECT_EQ(session.last_message, payload);
    EXPECT_EQ(session.pendingRead(), 0u);
}

/**
 * @test A text "SWITCH" flips the session to the binary16 protocol mid-stream
 * @brief After the switch, a binary frame is decoded by the new protocol; text and binary counters and
 *        the decoded payload are all exact.
 */
TEST(QuicProtocolStateMachine, ProtocolSwitchTextToBinary) {
    SwitchQuicSession session{0};

    session.append("SWITCH\n");
    ASSERT_TRUE(session.process());
    EXPECT_EQ(session.text_messages, 1u);

    const std::string payload = "after-switch";
    session.append(binary16_length_prefix(payload.size()));
    session.append(payload);

    ASSERT_TRUE(session.process());
    EXPECT_EQ(session.binary_messages, 1u);
    EXPECT_EQ(session.last_binary, payload);
}

// =============================================================================
// close_after_deliver + raw (protocol-less) session
// =============================================================================

/**
 * @test close_after_deliver flushes input, keeps output, and disables the protocol
 * @brief After delivering "bye\n" the read buffer is empty, the echoed "bye\n" remains in the output
 *        pipe, and protocol()->ok() is false — the documented "input flushed, output retained, protocol
 *        disabled" invariant.
 */
TEST(QuicProtocolStateMachine, CloseAfterDeliverFlushesInputAndKeepsOutput) {
    CloseAfterDeliverQuicSession session{0};

    session.append("bye\n");

    EXPECT_TRUE(session.process());
    EXPECT_EQ(session.pendingRead(), 0u);
    EXPECT_EQ(session.pendingWrite(), 4u);
    EXPECT_EQ(std::string_view(session.out().begin(), session.out().size()), "bye\n");
    EXPECT_FALSE(session.protocol()->ok());
}

/**
 * @test A protocol-less session keeps pending input and emits a pending_read event
 * @brief With no Protocol, raw bytes accumulate in the read buffer and a single pending_read event is
 *        delivered carrying the byte count.
 */
TEST(QuicProtocolStateMachine, RawSessionKeepsPendingInputWithoutProtocol) {
    RawQuicSession session{0};

    session.append("raw-bytes");

    EXPECT_TRUE(session.process());
    EXPECT_EQ(session.pendingRead(), 9u);
    EXPECT_EQ(session.pending_read_events, 1u);
    EXPECT_EQ(session.last_pending_read, 9u);
}

// =============================================================================
// BUFFER CAPS
// =============================================================================

/**
 * @test An oversize append is rejected and fails protocol processing with buffer_overflow
 * @brief A 4-byte read cap rejects a 5-byte append (returns false, no bytes buffered); process() then
 *        fails and the disconnection reason is buffer_overflow.
 */
TEST(QuicProtocolStateMachine, ReadCapOverflowFailsProtocolProcessing) {
    TextQuicSession session{0};
    session.set_max_read_buffer_size(4);

    EXPECT_FALSE(session.append("hello"));
    EXPECT_EQ(session.pendingRead(), 0u);

    EXPECT_FALSE(session.process());
    EXPECT_EQ(session.disconnection_reason(), static_cast<int>(async::event::disconnect_reason::buffer_overflow));
}

/**
 * @test An oversize publish is rejected with buffer_overflow
 * @brief A 4-byte write cap rejects a 5-byte publish (returns nullptr, no bytes queued) and records the
 *        buffer_overflow disconnection reason.
 */
TEST(QuicProtocolStateMachine, WriteCapOverflowRejectsPublish) {
    TextQuicSession session{0};
    session.set_max_write_buffer_size(4);

    EXPECT_EQ(session.publish("hello", std::size_t{5}), nullptr);
    EXPECT_EQ(session.pendingWrite(), 0u);
    EXPECT_EQ(session.disconnection_reason(), static_cast<int>(async::event::disconnect_reason::buffer_overflow));
}

/**
 * @test The octets a session's output holds may be published again
 * @brief With room after them, and when the queue has to move to make it: a compaction, a growth. The copy reads them
 *        where they are then (ASan: the overlap, the freed allocation; Huly QB-1284).
 */
TEST(QuicProtocolStateMachine, WhatTheOutputHoldsIsPublishedAgain) {
    const auto capacity = TextQuicSession{0}.out().capacity();
    for (const auto &[dead, live] : {std::pair<std::size_t, std::size_t>{0, 1000}, {capacity / 2 + 52, capacity / 2 - 52}, {0, capacity}}) {
        TextQuicSession session{0};
        std::string     text(live, 'a');
        for (std::size_t i = 0; i < live; ++i)
            text[i] = static_cast<char>('a' + (i * 7u + i / 26u) % 26u);
        ASSERT_NE(session.publish(std::string(dead, '-').c_str(), dead), nullptr);
        ASSERT_NE(session.publish(text.c_str(), live), nullptr);
        session.out().free_front(dead);
        const auto        size = live - 6;
        const char *const held = session.out().begin() + 4; // to const: a `char *` is an operand of the variadic publish()

        const char *const at = session.publish(held, size);

        EXPECT_EQ(at, session.out().end() - size);
        EXPECT_EQ(std::string(session.out().begin(), session.out().size()), text + text.substr(4, size)) << "read where they used to be";
    }
}

// =============================================================================
// DRAIN ACCOUNTING
// =============================================================================

/**
 * @test drain_stream_output accounts written bytes and resets the output pipe
 * @brief Before draining, bytes_written()==0; draining "typed\n" reports 6 bytes, empties the pipe,
 *        resets out() to its base, and bumps bytes_written() to 6.
 */
TEST(QuicProtocolStateMachine, DrainAccountsWrittenBytesAfterBackendAcceptsOutput) {
    TextQuicSession session{0};
    QuicDrainProbe  handler;
    std::size_t     sent = 0;

    session << "typed" << TextQuicSession::Protocol::end;
    ASSERT_EQ(session.bytes_written(), 0u);

    handler.drain(session, sent);

    EXPECT_EQ(sent, 6u);
    EXPECT_EQ(session.pendingWrite(), 0u);
    EXPECT_EQ(session.out().begin(), session.out().data());
    EXPECT_EQ(session.bytes_written(), 6u);
}

/**
 * @test A re-entrant append during drain preserves FIFO chunk ordering
 * @brief Appending "second\n" from inside the drain callback must NOT reorder the output: the two chunks
 *        come out as "first\n" then "second\n" and the pipe ends fully drained.
 */
TEST(QuicProtocolStateMachine, OutputPipeKeepsOrderWhenDrainIsReentered) {
    TextQuicSession          session{0};
    QuicDrainProbe           handler;
    std::vector<std::string> chunks;
    bool                     appended = false;

    session << "first" << TextQuicSession::Protocol::end;

    handler.drain_with(session, [&](std::uint64_t, std::uint64_t, std::span<const std::byte> data, bool) {
        chunks.emplace_back(reinterpret_cast<char const *>(data.data()), data.size());
        if (!appended) {
            appended = true;
            session << "second" << TextQuicSession::Protocol::end;
        }
    });

    ASSERT_EQ(chunks.size(), 2u);
    EXPECT_EQ(chunks[0], "first\n");
    EXPECT_EQ(chunks[1], "second\n");
    EXPECT_EQ(session.pendingWrite(), 0u);
    EXPECT_EQ(session.out().begin(), session.out().data());
}

// =============================================================================
// io_handler SESSION KEYING + FLOW CREDIT
// =============================================================================

/**
 * @test Sessions are keyed by (connection_id, stream_id)
 * @brief Feeding stream_data for connections 10 and 11 yields two distinct sessions with the right
 *        connection ids and parsed messages; the map holds exactly two.
 */
TEST(QuicProtocolStateMachine, SessionsAreKeyedByConnectionAndStreamId) {
    QuicDrainProbe handler;

    ASSERT_TRUE(handler.feed({10, 0, "first\n", true}));
    ASSERT_TRUE(handler.feed({11, 0, "second\n", true}));

    auto *first  = handler.session(10, 0);
    auto *second = handler.session(11, 0);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    EXPECT_NE(first, second);
    EXPECT_EQ(first->connection_id(), 10u);
    EXPECT_EQ(second->connection_id(), 11u);
    EXPECT_EQ(first->last_message, "first");
    EXPECT_EQ(second->last_message, "second");
    EXPECT_EQ(handler.session_count(), 2u);
}

/**
 * @test clearSessions(conn) removes only the matching connection's streams
 * @brief With conn10/stream0, conn10/stream4 and conn11/stream0 registered, clearSessions(10) drops both
 *        conn10 streams and keeps conn11, leaving exactly one session.
 */
TEST(QuicProtocolStateMachine, ConnectionCloseOnlyClearsMatchingConnectionStreams) {
    QuicDrainProbe handler;

    ASSERT_TRUE(handler.feed({10, 0, "first\n", true}));
    ASSERT_TRUE(handler.feed({10, 4, "first-other\n", true}));
    ASSERT_TRUE(handler.feed({11, 0, "second\n", true}));

    handler.clearSessions(10);

    EXPECT_EQ(handler.session(10, 0), nullptr);
    EXPECT_EQ(handler.session(10, 4), nullptr);
    auto *remaining = handler.session(11, 0);
    ASSERT_NE(remaining, nullptr);
    EXPECT_EQ(remaining->last_message, "second");
    EXPECT_EQ(handler.session_count(), 1u);
}

/**
 * @test session.dispose() removes only the disposing session's connection
 * @brief A server-owned session disposing itself unregisters only its (connection,stream) key; the other
 *        connection's session is intact.
 */
TEST(QuicProtocolStateMachine, SessionDisposeRemovesMatchingConnectionOnly) {
    ServerOwnedQuicProbe handler;

    ASSERT_TRUE(handler.feed({10, 0, "first\n", true}));
    ASSERT_TRUE(handler.feed({11, 0, "second\n", true}));

    auto *first = handler.session(10, 0);
    ASSERT_NE(first, nullptr);
    first->dispose();

    EXPECT_EQ(handler.session(10, 0), nullptr);
    auto *remaining = handler.session(11, 0);
    ASSERT_NE(remaining, nullptr);
    EXPECT_EQ(remaining->last_message, "second");
    EXPECT_EQ(handler.session_count(), 1u);
}

/**
 * @test Flow credit is returned only after the protocol consumes a full frame
 * @brief A partial "hello" (fin=false) leaves 5 bytes pending and grants zero credit; the completing
 *        " world\n" (fin=true) drains the buffer, delivers "hello world", and returns credit for all 12
 *        consumed bytes.
 */
TEST(QuicProtocolStateMachine, FlowCreditIsReturnedOnlyAfterProtocolConsumesBytes) {
    QuicDrainProbe handler;
    std::uint64_t  credited = 0;

    ASSERT_TRUE(handler.feed_with_credit({10, 0, "hello", false}, credited));
    auto *session = handler.session(10, 0);
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(session->pendingRead(), 5u);
    EXPECT_EQ(credited, 0u) << "no credit until a full frame is consumed";

    ASSERT_TRUE(handler.feed_with_credit({10, 0, " world\n", true}, credited));
    EXPECT_EQ(session->pendingRead(), 0u);
    EXPECT_EQ(session->last_message, "hello world");
    EXPECT_EQ(credited, 12u);
}

// =============================================================================
// SESSION BUFFER EDGE CASES — empty append + publish on a closed stream
// =============================================================================

/**
 * @test An empty append is an accepted no-op that buffers nothing
 * @brief append("") returns true (the documented empty-input short-circuit) without growing the read
 *        buffer or tripping the buffer-overflow guard, even when a tight read cap is set. Covers the
 *        `data.empty()` early-return branch of session::append that the framing tests never hit.
 */
TEST(QuicProtocolStateMachine, EmptyAppendIsAnAcceptedNoOp) {
    TextQuicSession session{0};
    session.set_max_read_buffer_size(1);

    EXPECT_TRUE(session.append(std::string_view{}));
    EXPECT_EQ(session.pendingRead(), 0u);
    EXPECT_EQ(session.disconnection_reason(), 0) << "an empty append must not trip buffer_overflow";

    // A non-empty append still buffers normally afterwards.
    EXPECT_TRUE(session.append("x"));
    EXPECT_EQ(session.pendingRead(), 1u);
}

/**
 * @test publish on a closed stream session is rejected with a null pointer
 * @brief After close() flips the stream to not-open, publish() short-circuits on the `!_open` guard and
 *        returns nullptr without queuing any bytes — the closed-stream rejection branch that the
 *        open-stream publish/flush tests never reach.
 */
TEST(QuicProtocolStateMachine, PublishOnClosedStreamSessionReturnsNull) {
    TextQuicSession session{0};
    ASSERT_TRUE(session.is_open());

    session.close();
    EXPECT_FALSE(session.is_open());

    EXPECT_EQ(session.publish("late", std::size_t{4}), nullptr) << "a closed stream must reject publish";
    EXPECT_EQ(session.pendingWrite(), 0u);
}
