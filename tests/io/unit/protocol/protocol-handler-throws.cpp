/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/protocol/protocol-handler-throws.cpp
 * @brief A shipped protocol lets what its io's handler throws out of `onMessage()`, to the read loop that contains it;
 *        the accept protocol contains it itself and goes on (Huly QB-1283).
 *
 * `IProtocol::onMessage()` and every shipped override were `noexcept`, and each calls its io's `on(message)` under it:
 * a handler that threw terminated the process. The read loops now contain it -- logged, the io ended with
 * `disconnect_reason::handler_error` (system/async-bases/async-bases-framing.cpp drives them) -- which they can do only
 * if the exception reaches them. Driven here against an in-memory io -- NO socket, NO event loop, in the mould of
 * varint-netstring-framing.cpp -- whose handler throws, each protocol is fed one whole frame and its `onMessage()` is
 * called as a read loop calls it:
 *   - the eight that hand a message to the io -- `basic_text` (`command`, `string`), `basic_binary`, `json`,
 *     `json_packed`, `netstring`, `varint_binary`, `handshake` -- let the handler's exception out, once, and stay
 *     `ok()`: a handler's exception is not a malformed message (`json` and `json_packed` caught it and called
 *     `not_ok()`: a protocol error, unlogged); a malformed JSON is still `not_ok()`, nothing thrown;
 *   - the interface and each override are no longer `noexcept`;
 *   - the accept protocol's message is ONE connection: what the acceptor's handler throws stays inside its
 *     `onMessage()` (still `noexcept`); a socket the handler did not take -- it threw first, or returned without
 *     moving it -- is closed (the read loop's flush() only forgets its descriptor, which leaked open), and one it took
 *     is left alone.
 */

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async/buffered_io.h>
#include <qb/io/protocol/accept.h>
#include <qb/io/protocol/handshake.h>
#include <qb/io/protocol/json.h>
#include <qb/io/protocol/netstring.h>
#include <qb/io/protocol/text.h>
#include <qb/io/protocol/varint.h>

namespace protocol_handler_throws_test {

/// What the handler throws: a type of its own, so that a test catches exactly it.
struct handler_threw : std::runtime_error {
    using std::runtime_error::runtime_error;
};

/// The handshake protocol's transport: a handshake that has completed.
struct DoneHandshake {
    [[nodiscard]] int
    do_handshake() noexcept {
        return 1;
    }
};

/// The `_IO_` of the protocols under test: an input pipe, the io components' message cap, a transport for the
/// handshake protocol, and a handler that counts, then throws.
class ThrowingIO {
    qb::allocator::pipe<char> _in;
    DoneHandshake             _transport;

public:
    using base_io_t = qb::io::async::buffered_io<ThrowingIO>; // the base the AProtocol layer befriends

    std::size_t handled = 0;

    qb::allocator::pipe<char> &
    in() noexcept {
        return _in;
    }
    [[nodiscard]] std::size_t
    max_message_size() const noexcept {
        return std::size_t{1} << 20;
    }
    DoneHandshake &
    transport() noexcept {
        return _transport;
    }
    void
    append(std::string_view data) {
        _in << data;
    }

    template <typename Message>
    void
    on(Message &&) {
        ++handled;
        throw handler_threw("the handler threw");
    }
};

/// Feed @p frame to a fresh @p Protocol, then call its `onMessage()` as a read loop does: the handler's exception
/// must come out of it, once, the protocol still ok.
template <template <typename> class Protocol>
void
expect_the_handler_exception_out(std::string_view frame) {
    ThrowingIO           io;
    Protocol<ThrowingIO> protocol(io);
    io.append(frame);
    const std::size_t size = protocol.getMessageSize();
    ASSERT_GT(size, 0u) << "the frame was not recognised whole";
    EXPECT_FALSE(noexcept(protocol.onMessage(size))) << "a noexcept onMessage() terminates on the handler's exception";
    EXPECT_THROW(protocol.onMessage(size), handler_threw);
    EXPECT_EQ(io.handled, 1u);
    EXPECT_TRUE(protocol.ok()) << "the handler's exception was taken for a malformed message";
}

template <typename IO>
using string_protocol = qb::protocol::text::string<IO>;
template <typename IO>
using command_protocol = qb::protocol::text::command<IO>;
template <typename IO>
using binary16_protocol = qb::protocol::text::binary16<IO>;
template <typename IO>
using json_protocol = qb::protocol::json<IO>;
template <typename IO>
using json_packed_protocol = qb::protocol::json_packed<IO>;
template <typename IO>
using netstring_protocol = qb::protocol::netstring<IO>;
template <typename IO>
using varint_protocol = qb::protocol::varint_binary<IO>;
template <typename IO>
using handshake_protocol = qb::io::protocol::handshake<IO>;

/// A socket the acceptor's handler receives: open, or closed -- by close(), counted, or by a move.
struct FakeSocket {
    bool        open   = true;
    std::size_t closes = 0;

    FakeSocket() = default;
    FakeSocket(FakeSocket &&other) noexcept
        : open(std::exchange(other.open, false)) {}
    FakeSocket &operator=(FakeSocket &&) = delete;

    [[nodiscard]] bool
    is_open() const noexcept {
        return open;
    }
    void
    close() noexcept {
        open = false;
        ++closes;
    }
};

/// The `_IO_` of the accept protocol: the socket just accepted, and a handler that throws, having taken it or not.
class ThrowingAcceptor {
public:
    using base_io_t = qb::io::async::buffered_io<ThrowingAcceptor>;

    FakeSocket  accepted;
    bool        take_it  = false;
    bool        throw_it = true;
    std::size_t handled  = 0;

    FakeSocket &
    getAccepted() noexcept {
        return accepted;
    }

    void
    on(FakeSocket &&socket) {
        ++handled;
        if (take_it) {
            FakeSocket taken{std::move(socket)}; // the server's session took it, then the acceptor's own code threw
            if (throw_it)
                throw handler_threw("the acceptor threw after the session took the connection");
            return;
        }
        if (throw_it)
            throw handler_threw("the session could not be made");
        // turned away: returned without taking the connection
    }
};

using accept_protocol = qb::io::protocol::accept<ThrowingAcceptor, FakeSocket>;

} // namespace protocol_handler_throws_test

using namespace protocol_handler_throws_test;

TEST(ProtocolHandlerThrows, TheInterfaceNoLongerDeclaresOnMessageNoexcept) {
    EXPECT_FALSE(noexcept(std::declval<qb::io::async::IProtocol &>().onMessage(std::size_t{})))
        << "IProtocol::onMessage() is noexcept: a handler's exception terminates the process";
}

TEST(ProtocolHandlerThrows, TextProtocolsLetTheHandlerExceptionOut) {
    expect_the_handler_exception_out<command_protocol>("hello\n");
    expect_the_handler_exception_out<string_protocol>(std::string_view("hello\0", 6));
}

TEST(ProtocolHandlerThrows, TheBinaryProtocolLetsTheHandlerExceptionOut) {
    expect_the_handler_exception_out<binary16_protocol>(std::string_view("\x00\x05hello", 7));
}

TEST(ProtocolHandlerThrows, JsonProtocolsLetTheHandlerExceptionOutAndStillRefuseAMalformedMessage) {
    expect_the_handler_exception_out<json_protocol>(std::string_view("{\"a\":1}\0", 8));

    const auto  packed = nlohmann::json::to_msgpack(nlohmann::json{{"a", 1}});
    std::string frame(reinterpret_cast<const char *>(packed.data()), packed.size());
    frame.push_back('\0'); // json_packed frames a MessagePack value and the NUL after it
    expect_the_handler_exception_out<json_packed_protocol>(frame);

    ThrowingIO                io;
    json_protocol<ThrowingIO> malformed(io);
    io.append(std::string_view("{bad\0", 5));
    const std::size_t size = malformed.getMessageSize();
    ASSERT_GT(size, 0u);
    EXPECT_NO_THROW(malformed.onMessage(size));
    EXPECT_FALSE(malformed.ok()) << "a malformed JSON is a protocol error";
    EXPECT_EQ(io.handled, 0u);
}

TEST(ProtocolHandlerThrows, NetstringAndVarintLetTheHandlerExceptionOut) {
    expect_the_handler_exception_out<netstring_protocol>("5:hello,");
    expect_the_handler_exception_out<varint_protocol>(std::string_view("\x05hello", 6));
}

TEST(ProtocolHandlerThrows, TheHandshakeProtocolLetsTheHandlerExceptionOut) {
    ThrowingIO                     io;
    handshake_protocol<ThrowingIO> protocol(io);
    const std::size_t              size = protocol.getMessageSize();
    ASSERT_GT(size, 0u) << "the handshake was not reported done";
    EXPECT_FALSE(noexcept(protocol.onMessage(size)));
    EXPECT_THROW(protocol.onMessage(size), handler_threw);
    EXPECT_EQ(io.handled, 1u);
}

TEST(ProtocolHandlerThrows, AnAcceptorWhoseHandlerThrowsClosesTheConnectionAndGoesOn) {
    ThrowingAcceptor acceptor;
    accept_protocol  protocol(acceptor);
    static_assert(noexcept(protocol.onMessage(std::size_t{1})), "the accept protocol contains its handler's exception");

    // The handler threw before taking the socket: closed here -- the read loop's flush() only forgets its descriptor,
    // which leaked open.
    ASSERT_EQ(protocol.getMessageSize(), 1u);
    EXPECT_NO_THROW(protocol.onMessage(1u));
    EXPECT_EQ(acceptor.handled, 1u);
    EXPECT_FALSE(acceptor.accepted.is_open());
    EXPECT_EQ(acceptor.accepted.closes, 1u);
    EXPECT_EQ(protocol.getMessageSize(), 0u) << "the connection was left open";
    EXPECT_TRUE(protocol.ok()) << "the acceptor goes on";

    // The handler took it, then threw: nothing left to close.
    acceptor.accepted.open   = true;
    acceptor.accepted.closes = 0;
    acceptor.take_it         = true;
    EXPECT_NO_THROW(protocol.onMessage(1u));
    EXPECT_EQ(acceptor.handled, 2u);
    EXPECT_FALSE(acceptor.accepted.is_open());
    EXPECT_EQ(acceptor.accepted.closes, 0u) << "a socket the handler took was closed again";
    EXPECT_TRUE(protocol.ok());

    // No throw: a handler that turns the connection away by returning -- closed too (it leaked before), and one that
    // takes it -- left alone.
    acceptor.accepted.open   = true;
    acceptor.accepted.closes = 0;
    acceptor.take_it         = false;
    acceptor.throw_it        = false;
    EXPECT_NO_THROW(protocol.onMessage(1u));
    EXPECT_FALSE(acceptor.accepted.is_open());
    EXPECT_EQ(acceptor.accepted.closes, 1u) << "a connection the handler turned away was left open";
    acceptor.accepted.open   = true;
    acceptor.accepted.closes = 0;
    acceptor.take_it         = true;
    EXPECT_NO_THROW(protocol.onMessage(1u));
    EXPECT_EQ(acceptor.accepted.closes, 0u) << "a socket the handler took was closed again";
    EXPECT_EQ(acceptor.handled, 4u);
}
