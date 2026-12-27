/**
 * @file qb/tests/io/unit/quic/quic-disposal-credit.cpp
 * @brief A connector returns a disposed session's unread input exactly once, even if the reset throws (Huly QB-1284).
 *
 * A session with no server stays in the registry after dispose(). The next flush ends its stream. A read that
 * found the session disposed of has already returned all its input. Otherwise the flush owes the unread tail
 * after the reset. In both cases two bytes remain in the session's input when the flush finds it.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup IO
 */

#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/async/quic.h>

#include "../../shared/quic_test_doubles.h"

namespace {

enum class Disposal { during_read, after_read };
enum class Reset { succeeds, throws };

struct Session : qb::io::use<Session>::quic::session {
    using Base = qb::io::use<Session>::quic::session;
    using Base::Base;

    Disposal disposal = Disposal::after_read;
};

/// One complete message and an incomplete second one in the same read.
struct FourBytes final : qb::io::async::AProtocol<Session> {
    explicit FourBytes(Session &session) noexcept
        : AProtocol(session) {}

    std::size_t
    getMessageSize() noexcept final {
        return _io.pendingRead() >= 4 ? 4 : 0;
    }

    void
    onMessage(std::size_t) noexcept final {
        if (_io.disposal == Disposal::during_read)
            _io.dispose();
    }

    void
    reset() noexcept final {}
};

struct Client : qb::io::async::quic::connector<Client, Session> {
    using connector::connector;
};

void
check_credit(Disposal disposal, Reset reset) {
    constexpr std::uint64_t connection = 42;
    auto                    backend    = std::make_unique<qb::io::test::FakeQuicBackend>();
    auto                   &observed   = *backend;
    Client                  client{std::move(backend)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    observed.peers      = {connection}; // the id its connection has
    auto *const session = client.open_bidirectional_stream_session(connection);
    ASSERT_NE(session, nullptr);
    const auto id     = session->id();
    session->disposal = disposal;
    ASSERT_NE(session->switch_protocol<FourBytes>(*session), nullptr);

    qb::io::quic::backend_event data{};
    data.type          = qb::io::quic::backend_event::kind::stream_data;
    data.connection_id = connection;
    data.stream_id     = id;
    for (char c : std::string_view{"abcdxy"})
        data.payload.push_back(static_cast<std::byte>(c));
    observed.queued_events.push_back(std::move(data));
    client.poll();

    const bool during = disposal == Disposal::during_read;
    ASSERT_EQ(client.stream_session(connection, id), session);
    ASSERT_EQ(session->pendingRead(), 2u);
    ASSERT_EQ(session->is_disposed(), during);
    ASSERT_EQ(observed.extended_bytes, during ? 6u : 4u);
    ASSERT_EQ(observed.extended_connection_id, connection);
    ASSERT_EQ(observed.extended_stream_id, id);
    if (!during)
        session->dispose();
    ASSERT_EQ(client.stream_session(connection, id), session);
    ASSERT_EQ(observed.call_log, "c") << "only the read has returned credit so far";

    if (reset == Reset::throws) {
        observed.throw_on_next_reset = true;
        EXPECT_THROW(static_cast<void>(client.flush_stream_session(*session)), std::runtime_error);
    } else {
        EXPECT_FALSE(client.flush_stream_session(*session));
    }
    EXPECT_EQ(client.stream_session(connection, id), nullptr);
    EXPECT_EQ(observed.reset_connection_id, connection);
    EXPECT_EQ(observed.reset_stream_id, id);
    EXPECT_EQ(observed.reset_stream_code, 1u);
    EXPECT_EQ(observed.extended_connection_id, connection);
    EXPECT_EQ(observed.extended_stream_id, id);
    EXPECT_EQ(observed.extended_bytes, 6u);
    EXPECT_EQ(observed.call_log, during ? "cr" : "crc") << "only an unread tail still owed is returned after the reset";

    client.poll();
    EXPECT_EQ(observed.reset_stream_calls, 1);
    EXPECT_EQ(observed.extend_stream_credit_calls, during ? 1 : 2);
    EXPECT_EQ(observed.extended_bytes, 6u);
}

TEST(QuicDisposalCredit, FlushReturnsTheUnreadTailAfterReset) {
    check_credit(Disposal::after_read, Reset::succeeds);
}

TEST(QuicDisposalCredit, FlushReturnsTheUnreadTailEvenWhenResetThrows) {
    check_credit(Disposal::after_read, Reset::throws);
}

TEST(QuicDisposalCredit, FlushKeepsTheCreditAlreadyReturnedByTheRead) {
    check_credit(Disposal::during_read, Reset::succeeds);
}

TEST(QuicDisposalCredit, FlushKeepsTheCreditAlreadyReturnedByTheReadWhenResetThrows) {
    check_credit(Disposal::during_read, Reset::throws);
}

} // namespace
