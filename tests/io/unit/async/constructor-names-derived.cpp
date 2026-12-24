/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/async/constructor-names-derived.cpp
 * @brief The constructors of qb-io's CRTP bases that name their derived object while it is under construction.
 *
 * A qb-io component attaches the protocol its derived class declares from its own constructor --
 * `switch_protocol<typename _Derived::Protocol>(static_cast<_Derived &>(*this))` --, so that `protocol()` is usable
 * in the derived constructor's body; and `base<>` registers its derived object as an event's handler the same way.
 * The reference names an object whose own constructor has not run: it is handed on and kept, nothing of the object
 * is used. One case a constructor:
 *
 *   - what the protocol keeps is the address of the complete object, and it is attached before the derived
 *     constructor's body runs -- with any compiler, any build;
 *   - the derived class is POLYMORPHIC and a polymorphic base is constructed before the qb-io base, as `qb::Actor`
 *     is in an actor that is a client: while the qb-io base is constructed the object's vptr names that first base.
 *     clang's `-fsanitize=vptr` reads the vptr at such a cast and reported every one of these constructors
 *     ("downcast of address ... which does not point to an object of type ..."): under a build that carries the
 *     check -- the `sanitize` preset with clang, where qb asks for `vptr` by name beside `undefined` -- a case whose
 *     constructor is reported aborts. `-fsanitize=cfi-derived-cast`, with `-flto -fvisibility=hidden`, asks the same
 *     of the same cast. `QB_NO_SANITIZE_VPTR` (qb/utility/branch_hints.h) keeps the two out of them.
 *
 * No socket is opened and no file is watched: the objects are constructed and destroyed.
 */

#include <cstddef>
#include <cstdint>

#include <gtest/gtest.h>

#include <qb/io/async.h>

namespace constructor_names_derived_test {

/// A polymorphic base constructed BEFORE the qb-io base: the object's vptr names it while the qb-io base is
/// constructed.
struct first {
    virtual ~first() = default;
};

/// A protocol that only keeps its component, as every protocol's constructor does, and says which one it kept.
template <typename IO>
class keeps final : public qb::io::async::AProtocol<IO> {
public:
    struct message {};

    /// The protocol of this type constructed last and still alive: the one its component's base attached.
    static inline keeps *last = nullptr;

    explicit keeps(IO &io) noexcept
        : qb::io::async::AProtocol<IO>(io) {
        last = this;
    }
    ~keeps() override {
        if (last == this)
            last = nullptr;
    }

    [[nodiscard]] IO const *
    kept() const noexcept {
        return &this->_io;
    }

    std::size_t
    getMessageSize() noexcept final {
        return 0;
    }
    void
    onMessage(std::size_t) final {}
    void
    reset() noexcept final {}
};

/// Whether `Object`'s protocol is attached, and keeps `object`: asked from the derived constructor's body.
template <typename Object>
[[nodiscard]] bool
attached_to(Object const *object) noexcept {
    return keeps<Object>::last != nullptr && keeps<Object>::last->kept() == object;
}

/// tcp/client.h, the standalone client.
class TcpClient final
    : public first
    , public qb::io::use<TcpClient>::tcp::client<> {
public:
    using Protocol = keeps<TcpClient>;
    const bool attached_before_body;

    TcpClient()
        : attached_before_body(attached_to(this)) {}
};

/// tcp/client.h, the client of a server: a session.
class TcpServer;
class TcpSession final
    : public first
    , public qb::io::use<TcpSession>::tcp::client<TcpServer> {
public:
    using Protocol = keeps<TcpSession>;
    const bool attached_before_body;

    explicit TcpSession(TcpServer &server)
        : client(server)
        , attached_before_body(attached_to(this)) {}
};
class TcpServer : public qb::io::use<TcpServer>::tcp::server<TcpSession> {};

/// udp/client.h.
class UdpClient final
    : public first
    , public qb::io::use<UdpClient>::udp::client {
public:
    using Protocol = keeps<UdpClient>;
    const bool attached_before_body;

    UdpClient()
        : attached_before_body(attached_to(this)) {}
};

/// udp/server.h.
class UdpServer final
    : public first
    , public qb::io::use<UdpServer>::udp::server {
public:
    using Protocol = keeps<UdpServer>;
    const bool attached_before_body;

    UdpServer()
        : attached_before_body(attached_to(this)) {}
};

/// file.h.
class File final
    : public first
    , public qb::io::use<File>::file {
public:
    using Protocol = keeps<File>;
    const bool attached_before_body;

    File()
        : attached_before_body(attached_to(this)) {}
};

/// quic/stream.h: a stream session, through each of `session_base`'s three constructors.
class QuicStream final
    : public first
    , public qb::io::use<QuicStream>::quic::stream_session {
    using base_t = qb::io::use<QuicStream>::quic::stream_session;

public:
    using Protocol = keeps<QuicStream>;
    const bool attached_before_body;

    QuicStream()
        : attached_before_body(attached_to(this)) {}
    explicit QuicStream(std::uint64_t stream_id)
        : base_t(stream_id)
        , attached_before_body(attached_to(this)) {}
    QuicStream(std::uint64_t connection_id, std::uint64_t stream_id)
        : base_t(connection_id, stream_id)
        , attached_before_body(attached_to(this)) {}
};

/// io.h, `base<>` with a class of an application's own: the registration keeps the object as its timer's handler.
class Watcher final
    : public first
    , public qb::io::async::base<Watcher, qb::io::async::event::timer> {
public:
    int fired = 0;

    void
    on(qb::io::async::event::timer &) noexcept {
        ++fired;
    }
    void
    arm() noexcept {
        this->_async_event.start(0.);
    }
};

class ConstructorNamesDerived : public ::testing::Test {
protected:
    void
    TearDown() override {
        qb::io::async::listener::current.clear();
    }

    /// `object`'s base attached its protocol before the derived constructor's body, and the protocol keeps `object`.
    template <typename Object>
    static void
    expect_attached(Object const &object) {
        ASSERT_NE(keeps<Object>::last, nullptr) << "the base's constructor attached no protocol";
        EXPECT_EQ(keeps<Object>::last->kept(), &object) << "the protocol keeps another address than its component's";
        EXPECT_TRUE(object.attached_before_body) << "the protocol was not attached when the derived constructor's body ran";
    }
};

TEST_F(ConstructorNamesDerived, TheStandaloneTcpClientAttachesItsProtocol) {
    TcpClient client;
    expect_attached(client);
    EXPECT_EQ(client.protocol(), keeps<TcpClient>::last);
}

TEST_F(ConstructorNamesDerived, TheTcpSessionOfAServerAttachesItsProtocol) {
    TcpServer  server;
    TcpSession session(server);
    expect_attached(session);
    EXPECT_EQ(session.protocol(), keeps<TcpSession>::last);
    EXPECT_EQ(&session.server(), &server);
}

TEST_F(ConstructorNamesDerived, TheUdpClientAttachesItsProtocol) {
    UdpClient client;
    expect_attached(client);
    EXPECT_EQ(client.protocol(), keeps<UdpClient>::last);
}

TEST_F(ConstructorNamesDerived, TheUdpServerAttachesItsProtocol) {
    UdpServer server;
    expect_attached(server);
    EXPECT_EQ(server.protocol(), keeps<UdpServer>::last);
}

TEST_F(ConstructorNamesDerived, TheFileAttachesItsProtocol) {
    File file;
    expect_attached(file);
}

TEST_F(ConstructorNamesDerived, TheQuicStreamSessionAttachesItsProtocolFromEachConstructor) {
    {
        QuicStream stream;
        expect_attached(stream);
        EXPECT_EQ(stream.protocol(), keeps<QuicStream>::last);
    }
    {
        QuicStream stream(std::uint64_t{4});
        expect_attached(stream);
        EXPECT_EQ(stream.id(), 4u);
    }
    {
        QuicStream stream(std::uint64_t{7}, std::uint64_t{8});
        expect_attached(stream);
        EXPECT_EQ(stream.connection_id(), 7u);
        EXPECT_EQ(stream.id(), 8u);
    }
    EXPECT_EQ(keeps<QuicStream>::last, nullptr) << "a stream session's protocol outlived it";
}

TEST_F(ConstructorNamesDerived, TheBaseRegistersItsDerivedObjectAsTheHandler) {
    Watcher watcher;
    watcher.arm();
    for (int pass = 0; pass != 8 && watcher.fired == 0; ++pass)
        qb::io::async::run(EVRUN_ONCE);
    EXPECT_EQ(watcher.fired, 1) << "the timer the base registered did not reach its derived object's handler";
}

} // namespace constructor_names_derived_test
