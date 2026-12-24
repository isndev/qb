/**
 * @file qb/tests/io/unit/async/program-arguments.cpp
 * @brief The types a program's class template was given are not looked into: qb's io bases on a class over an argument
 *        that is an error to instantiate, which the class never uses.
 * @details A function of qb's called without its namespace, or an operator, with an object of the class is looked up by
 *          argument: in the class, its bases, and the types it was given, which are instantiated for it. A class of the
 *          program's that was given one that cannot be compiled in 3.3.0. Each case is such a class, on one of the
 *          bases, and does what makes the base's functions be compiled: it is made, started, told its end.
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
 */

#include <chrono>
#include <cstddef>
#include <string_view>
#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/protocol/json.h>
#include <qb/io/protocol/text.h>
#if QB_HAS_QUIC
#include <qb/io/async/quic/stream.h>
#endif

namespace program_arguments_test {

using namespace std::chrono_literals;
namespace async = qb::io::async;

template <typename T>
struct never {
    static_assert(sizeof(T) == 0, "a type the program's class was given was instantiated");
};
using given = never<int>;

/// What the bases tell the class: its end is counted, the rest is taken.
struct told {
    int ends = 0;
    void
    on(async::event::disconnected &&) {
        ++ends;
    }
    template <typename Event>
    void
    on(Event &&) {}
};

template <typename T>
class ReadsDatagrams
    : public told
    , public async::input<ReadsDatagrams<T>>
    , public qb::io::transport::udp {
public:
    using Protocol                   = qb::protocol::text::command<ReadsDatagrams>;
    static constexpr bool has_server = false;
    ReadsDatagrams() {
        this->template switch_protocol<Protocol>(*this);
    }
    using told::on;
};

/// An `io<>` over a stream, with a timer, by each of qb's framings.
template <typename T, template <typename> class Framed>
class Timed
    : public told
    , public async::io<Timed<T, Framed>>
    , public async::with_timeout<Timed<T, Framed>>
    , public qb::io::transport::tcp {
public:
    using Protocol                   = Framed<Timed>;
    static constexpr bool has_server = false;
    Timed()
        : async::with_timeout<Timed>(1s) {
        this->template switch_protocol<Protocol>(*this);
        async::io<Timed>::publish(std::string_view("x"));
    }
    using told::on;
};

/// An object that serves every peer: a timer's handler that throws does not end it.
struct serves_every_peer : qb::io::transport::tcp {
    static constexpr bool accepts_connections = true;
};
template <typename T, typename Transport>
class TimedHalves
    : public told
    , public async::input<TimedHalves<T, Transport>>
    , public async::output<TimedHalves<T, Transport>>
    , public async::with_timeout<TimedHalves<T, Transport>>
    , public Transport {
public:
    using in_t  = async::input<TimedHalves>;
    using out_t = async::output<TimedHalves>;
    using in_t::disconnect;
    using Protocol                   = qb::protocol::text::command<TimedHalves>;
    static constexpr bool has_server = false;
    TimedHalves()
        : async::with_timeout<TimedHalves>(1s) {
        in_t::template switch_protocol<Protocol>(*this);
        out_t::publish(std::string_view("x"));
    }
    ~TimedHalves() {
        in_t::_async_event.stop();
        out_t::_async_event.stop();
    }
    using told::on;
};

/// An object its handlers may destroy.
template <typename T>
class Destroyable
    : public told
    , public async::io<Destroyable<T>>
    , public async::destructible_in_handlers<Destroyable<T>>
    , public qb::io::transport::tcp {
public:
    using Protocol                   = qb::protocol::text::command<Destroyable>;
    static constexpr bool has_server = false;
    Destroyable() {
        this->template switch_protocol<Protocol>(*this);
    }
    using told::on;
};

/// A socket of the program's, given the type: the transport carries it, and the class on it names it.
template <typename T, typename Socket, bool secure>
struct wire : Socket {
    using Socket::Socket;
};
template <typename T, typename Socket, bool secure>
struct carrier : qb::io::stream<wire<T, Socket, secure>> {
    static constexpr bool
    is_secure() noexcept {
        return secure;
    }
};
template <typename Transport>
class OnItsWire
    : public told
    , public async::tcp::client<OnItsWire<Transport>, Transport, void> {
public:
    using Protocol = qb::protocol::text::command<OnItsWire>;
    using told::on;
};

template <typename T>
class Client
    : public told
    , public qb::io::use<Client<T>>::tcp::template client<> {
public:
    using Protocol = qb::protocol::text::command<Client>;
    using told::on;
};

template <typename T>
class Accepts
    : public told
    , public qb::io::use<Accepts<T>>::tcp::acceptor {
public:
    using told::on;
};

/// A server's class, and a session's that knows it: the argument is the server's.
template <typename T>
class Server;
class Session
    : public told
    , public qb::io::use<Session>::tcp::client<Server<given>> {
public:
    using Protocol = qb::protocol::text::command<Session>;
    explicit Session(Server<given> &server)
        : qb::io::use<Session>::tcp::client<Server<given>>(server) {}
    using told::on;
};
template <typename T>
class Server
    : public told
    , public qb::io::use<Server<T>>::tcp::template server<Session> {
public:
    using told::on;
};

#ifdef QB_HAS_SSL
template <typename T>
class SecureClient
    : public told
    , public qb::io::use<SecureClient<T>>::tcp::ssl::template client<> {
public:
    using Protocol = qb::protocol::text::command<SecureClient>;
    using told::on;
};
template <typename T>
class SecureAccepts
    : public told
    , public qb::io::use<SecureAccepts<T>>::tcp::ssl::acceptor {
public:
    using told::on;
};
#endif
#if QB_HAS_QUIC
template <typename T>
class Stream
    : public told
    , public async::quic::client<Stream<T>, void> {
public:
    using Protocol = qb::protocol::text::command<Stream>;
    Stream() {
        this->template switch_protocol<Protocol>(*this);
    }
    using told::on;
};
#endif

class ProgramArguments : public ::testing::Test {
protected:
    void
    SetUp() override {
        async::init();
    }
    void
    TearDown() override {
        async::listener::current.clear();
    }
    /// Made, asked to end, and the loop gone through: the functions of its bases are compiled, and some are run.
    template <typename Object, typename... Args>
    static void
    lives(Args &...args) {
        Object object(args...);
        object.disconnect(1);
        async::run(EVRUN_NOWAIT);
        EXPECT_FALSE(object.is_connected());
    }
};

} // namespace program_arguments_test

using namespace program_arguments_test;

TEST_F(ProgramArguments, OfAReaderOfDatagrams) {
    lives<ReadsDatagrams<given>>();
}

TEST_F(ProgramArguments, OfAConnectionByEachFraming) {
    lives<Timed<given, qb::protocol::text::command>>();
    lives<Timed<given, qb::protocol::text::command_view>>();
    lives<Timed<given, qb::protocol::text::string>>();
    lives<Timed<given, qb::protocol::text::binary16>>();
    lives<Timed<given, qb::protocol::json>>();
    lives<Timed<given, qb::protocol::json_packed>>();
}

template <typename Object>
static void
lives_on_two_halves() {
    Object object;
    object.disconnect(1);
    async::run(EVRUN_NOWAIT);
    EXPECT_FALSE(static_cast<async::input<Object> &>(object).is_connected());
}

TEST_F(ProgramArguments, OfAConnectionOnTwoHalves) {
    lives_on_two_halves<TimedHalves<given, qb::io::transport::tcp>>();
    lives_on_two_halves<TimedHalves<given, serves_every_peer>>();
}

TEST_F(ProgramArguments, OfAnObjectItsHandlersMayDestroy) {
    lives<Destroyable<given>>();
}

TEST_F(ProgramArguments, OfASocketOfTheProgram) {
    lives<OnItsWire<carrier<given, qb::io::tcp::socket, false>>>();
#ifdef QB_HAS_SSL
    lives<OnItsWire<carrier<given, qb::io::tcp::ssl::socket, true>>>();
#endif
}

TEST_F(ProgramArguments, OfAClient) {
    lives<Client<given>>();
#ifdef QB_HAS_SSL
    lives<SecureClient<given>>();
#endif
}

TEST_F(ProgramArguments, OfAnAcceptor) {
    lives<Accepts<given>>();
#ifdef QB_HAS_SSL
    lives<SecureAccepts<given>>();
#endif
}

TEST_F(ProgramArguments, OfAServerItsSessionKnows) {
    Server<given> server;
    lives<Session>(server);
    ASSERT_NE(server.registerSession({}), nullptr);
    EXPECT_EQ(server.session_count(), 1u);
    server.stream(std::string_view("x"));
    server.unregisterSession(server.sessions().begin()->first); // ended here, removed by the loop's next pass
    async::run(EVRUN_NOWAIT);
    EXPECT_EQ(server.session_count(), 0u);
}

#if QB_HAS_QUIC
TEST_F(ProgramArguments, OfAQuicStreamsSession) {
    lives<Stream<given>>();
}
#endif
