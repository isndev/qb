/**
 * @file qb/tests/io/system/udp/datagram-spellings.cpp
 * @brief Every spelling the texts give for a datagram object's `publish()` compiles where they give it, and a call that
 *        reads as the transport's `publish(data, size)` is refused at compile time (Huly QB-1284).
 *
 * `publish` is a member of both bases of `async::udp::server` / `client` -- the async base's, which publishes ONE
 * datagram an expression, and `transport::udp`'s, `publish(data, size)` -- and of every class over an async base and
 * that transport: a call that names neither base was an ambiguous lookup, whatever its arguments. So `publish(a, b) <<
 * c;`, `publish() << a;` and `auto &&d = publish();`, the spellings every text gives, did not compile in the
 * members of the classes the texts name. The two classes now bring the async base's `publish` into
 * their scope, as `async::tcp::client` does, and an application's class over a base and the transport writes the same
 * using-declaration.
 *
 * The transport's `publish(data, size)` is then hidden there. Called unqualified, the pair would be a datagram of two
 * operands -- `publish("abc", 3)` the four octets "abc3" --: a datagram component's `publish()` refuses a pointer to
 * `char` and an integer at compile time, and the transport's is spelled `qb::io::transport::udp::publish(data, size)`
 * -- from `qb::`. The reason is the language's: the name before a
 * `::` is looked up among namespaces and types alone -- the member function `transport()` every async class has is no
 * part of that lookup --, so `transport::udp::publish(data, size)` fails in a class of an application's for want of a
 * namespace `transport` in scope there, and compiles, and calls the transport's, where `qb::io` is in scope:
 * `InScope` below, behind a `using namespace qb::io;`.
 *
 * A CHARACTER or a `bool` is no count of octets: under a refusal of every integral type as a count,
 * `publish("PONG", Protocol::end)` -- the end byte of qb's own line protocols is a `char` --, `publish(text.c_str(),
 * '\n')` and `publish("on=", true)` selected the deleted overload on a datagram object, where a stream object compiles
 * the same line. They are two operands again; `signed char` and `unsigned char` -- `int8_t`, `uint8_t` -- stay counts.
 * `char8_t` and `wchar_t` are read as characters only where the dialect HAS them as types:
 * under `-fno-char8_t` / `/Zc:char8_t-` the first is no keyword, and under MSVC's `/Zc:wchar_t-` the second is
 * `unsigned short` -- `std::uint16_t`, a count, refused in every dialect. Those dialects are compiled with every tree
 * by the units of udp/dialects: this file is the default dialect's.
 *
 * This file is a BUILD witness first: without the using-declarations it does not compile (the ambiguous lookups, in the
 * classes' members), without the refusal its `static_assert`s fail, and with every integral type refused the lines that
 * pass a character or a `bool` do not compile. Its cases run each spelling, and read the one datagram each must be.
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
 * @ingroup Tests
 */

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/tcp/client.h>
#include <qb/io/async/udp/client.h>
#include <qb/io/async/udp/server.h>
#include <qb/io/protocol/text.h>
#include <qb/io/system/sys__socket.h>
#include <qb/io/transport/tcp.h>
#include <qb/io/transport/udp.h>
#include <qb/io/udp/socket.h>

using namespace std::chrono_literals;

namespace datagram_spellings_test {

using steady = std::chrono::steady_clock;

/// A protocol that frames a datagram whole: its message is everything the read put in the input buffer.
template <typename IO>
class WholeDatagram : public qb::io::async::AProtocol<IO> {
public:
    struct message {
        std::string text;
    };

    explicit WholeDatagram(IO &io) noexcept
        : qb::io::async::AProtocol<IO>(io) {}

    std::size_t
    getMessageSize() noexcept final {
        return static_cast<qb::io::transport::udp &>(this->_io).in().size();
    }
    void
    onMessage(std::size_t size) final {
        this->_io.on(message{std::string(static_cast<qb::io::transport::udp &>(this->_io).in().cbegin(), size)});
    }
    void
    reset() noexcept final {}
};

/// As the texts write it: an `async::udp::server` whose own members publish through every spelling they give -- nine
/// statements, nine datagrams.
class Server : public qb::io::async::udp::server<Server> {
public:
    using Protocol = WholeDatagram<Server>;

    // Application fields sharing internal queue names cannot change a record boundary or a retry.
    int seal_datagram = 0, cut_datagram = 0, datagram_begun = 0, datagram_place = 0;
    int begins_past_the_cap = 0, out_as_it_stands = 0, kept_head_may_leave = 0;
    int _write_pass = 0, _head_tries = 0;
    // Nor its input, nor the bound of its queue.
    int in = 0, pendingRead = 0, max_write_buffer_size = 0;

    void
    on(Protocol::message &&request) {
        *this << "[" << request.text << "]";
    }

    void
    spell_every_text() {
        publish(std::string_view("a"), std::string_view("b")) << std::string_view("c"); // "abc"
        publish() << std::string_view("d") << std::string_view("e");                    // "de"
        {
            auto &&datagram = publish(); // held by name: one datagram, to its scope's end
            datagram << std::string_view("f");
            datagram << std::string_view("g");
        } // "fg"
        {
            auto datagram = publish(); // guaranteed elision
            datagram << std::string_view("h");
        } // "h"
        {
            const auto &datagram = publish(std::string_view("i")); // takes no `<<`: its end delayed to here
            static_cast<void>(datagram);
        } // "i"
        *this << std::string_view("j") << std::string_view("k"); // "jk"
        // A text and a CHARACTER, a text and a `bool`: two operands, as on a stream object (as counts: refused).
        publish("no", '!');   // "no!"
        publish("on=", true); // "on=1"
        // The transport's, named IN FULL: `size` octets at `data`, a datagram of its own. It asks nothing of the loop.
        static_cast<void>(qb::io::transport::udp::publish("lmn", 2)); // "lm"
        this->ready_to_write();
    }
};

/// The same for an `async::udp::client`.
class Client : public qb::io::async::udp::client<Client> {
    // The program has its own names for a queue. The datagram builder and the write pass
    // must use the transport's queue even when these members are private.
    struct out {};
    struct head_writes_on {};

public:
    static constexpr bool has_reset_on_pending_read = false;
    using Protocol                                  = WholeDatagram<Client>;

    std::vector<std::string> replies;

    void
    on(Protocol::message &&reply) {
        replies.push_back(std::move(reply.text));
    }

    void
    spell_every_text() {
        publish(std::string_view("a"), std::string_view("b")) << std::string_view("c"); // "abc"
        publish() << std::string_view("d");                                             // "d"
        publish("no", '!');                                                             // "no!"
        static_cast<void>(qb::io::transport::udp::publish("xyz", 2));                   // "xy": the transport's, in full
        auto &&datagram = publish();
        datagram << std::string_view("e") << std::string_view("f"); // "ef", at the end of this member
    }
};

static_assert(qb::io::async::detail::resets_input_per_read<Client>);
static_assert(qb::io::async::detail::answers_what_it_took<Client>);
static_assert(qb::io::async::detail::asks_write_passes<Client> == qb::io::async::detail::asks_write_passes<qb::io::async::udp::client<Client>>);

/// A server of LINES (`qb::protocol::text::command`, whose `end` is a `char`): the line `publish("PONG",
/// Protocol::end)`, in a member -- one datagram, the text and its end byte.
class Lines : public qb::io::async::udp::server<Lines> {
public:
    using Protocol = qb::protocol::text::command<Lines>;

    void
    on(Protocol::message &&) {}

    void
    spell_every_text() {
        publish("PONG", Protocol::end);       // "PONG\n"
        *this << "PING" << Protocol::end;     // "PING\n": what the same line spells through `<<`
        const std::string text("line");       // ... and a text with a separator
        publish(text.c_str(), Protocol::end); // "line\n"
    }
};

/// What an application's own class over an async base and the transport writes: the using-declaration, itself. Over
/// `async::output<>` ...
class OwnWriter
    : public qb::io::async::output<OwnWriter>
    , public qb::io::transport::udp {
public:
    using qb::io::async::output<OwnWriter>::publish;

    ~OwnWriter() {
        this->_async_event.stop(); // before transport::udp, a later base, closes the socket
    }

    void
    on(qb::io::async::event::disconnected &&) {}

    void
    spell_every_text() {
        publish(std::string_view("a"), std::string_view("b")) << std::string_view("c"); // "abc"
        publish() << std::string_view("d");                                             // "d"
        publish("on=", false);                                                          // "on=0"
        static_cast<void>(qb::io::transport::udp::publish("xyz", 2));                   // "xy": the transport's, in full
        auto &&datagram = publish();
        datagram << std::string_view("e") << std::string_view("f"); // "ef", at the end of this member
    }
};

/// An object whose members keep a name past a second operand.
class KeptByName : public OwnWriter {
public:
    void
    spell_every_text() {
        static_assert(!std::is_reference_v<decltype(*this << "a" << "b" << 'c')>, "`auto &r` would name a datagram that ended");
        static_assert(!std::is_reference_v<decltype(publish("a") << "b")>);
        {
            auto &&datagram = *this << std::string_view("a") << std::string_view("b");
            datagram << std::string_view("c");
        } // "abc"
        {
            auto datagram = publish("d", 'e') << std::string_view("f") << std::string_view("g");
            datagram << std::string_view("h") << std::string_view("i");
        } // "defghi"
        {
            auto &&datagram = *this << std::string_view("j");
            static_cast<void>(std::move(datagram) << std::string_view("k")); // "jk": given on, it ends with the statement
            datagram << std::string_view("lost");                            // the name holds nothing any more
        }
        pendingWrite() != 0 ? *this << std::string_view("l") << 'm' : *this << std::string_view("no"); // "lm"
    }
};

/// ... and a class that writes NO using-declaration: the name stays ambiguous there, as the texts say -- only `*this <<
/// x`, a member of the async base alone, publishes.
class Unspelled
    : public qb::io::async::output<Unspelled>
    , public qb::io::transport::udp {
public:
    ~Unspelled() {
        this->_async_event.stop();
    }

    void
    on(qb::io::async::event::disconnected &&) {}
};

/// A writer that also keeps a copy of what it says for another peer, and names that copy's output with the name the
/// transport gives its own proxy. No component of qb stands between this class and its transport: every name the builder
/// asks of the datagram is one it could find here.
class Mirroring
    : public qb::io::async::output<Mirroring>
    , public qb::io::transport::udp {
    qb::io::transport::udp _mirror;

public:
    using qb::io::async::output<Mirroring>::publish;

    int seal_datagram = 0, cut_datagram = 0, datagram_begun = 0, datagram_place = 0;
    int begins_past_the_cap = 0, kept_head_may_leave = 0, _write_pass = 0;

    ~Mirroring() {
        this->_async_event.stop();
    }

    [[nodiscard]] auto &
    out_as_it_stands() {
        return _mirror.out();
    }
    [[nodiscard]] std::size_t
    mirrored() const noexcept {
        return _mirror.pendingWrite();
    }

    void
    on(qb::io::async::event::disconnected &&) {}
};

/// A STREAM object, whose `publish` its class brings into scope the same way (`async::tcp::client`): nothing of the
/// refusal is its.
class Stream : public qb::io::async::tcp::client<Stream, qb::io::transport::tcp> {
public:
    void
    on(qb::io::async::event::disconnected &&) {}
};

/// The transport's `publish(data, size)` spelled SHORT, where the language finds it: a
/// class of an application's in a namespace that brings `qb::io` into scope. The name before `::` is looked up among
/// namespaces and types alone, so `transport` is `qb::io::transport` here -- never the member function `transport()`
/// of the class, which that lookup does not consider -- and the call is the transport's: two octets, a datagram of
/// its own. In a namespace without the using-directive the same line does not compile -- "'transport' is not a class,
/// namespace, or enumeration", g++ and clang say: a build that must fail is no part of this file.
namespace in_scope {
using namespace qb::io;

class InScope : public async::udp::server<InScope> {
public:
    using Protocol = WholeDatagram<InScope>;

    void
    on(Protocol::message &&) {}

    void
    spell_every_text() {
        static_cast<void>(transport::udp::publish("lmn", 2)); // "lm": the transport's, found through `qb::io`
        static_cast<void>(this->transport());                 // ... and the member function is still the socket's
        this->ready_to_write();
    }
};
} // namespace in_scope
using in_scope::InScope;

/// An unscoped enumeration, which a size may be -- and one whose underlying type is `char`: a count all the same, as
/// the texts say (an enumeration is no character type).
enum octets_t { three_octets = 3 };
enum small_octets_t : char { two_octets = 2 };

/// Whether `object.publish(args...)` is a call the compiler takes: the lookup of the name in `Object`, the overload
/// chosen, and that it is not a deleted one.
template <typename Object, typename... Args>
concept publishes = requires(Object &object, Args &&...args) { object.publish(std::forward<Args>(args)...); };

// What the texts give compiles, on each class they give it for.
static_assert(publishes<Server>);
static_assert(publishes<Server, std::string_view>);
static_assert(publishes<Server, std::string_view, std::string_view>);
static_assert(publishes<Server, char const (&)[4]>);                   // a literal alone: one operand
static_assert(publishes<Server, char const (&)[4], std::string_view>); // a literal and a text: two operands
static_assert(publishes<Server, char const (&)[4], double>);           // a literal and a value that is no size
static_assert(publishes<Server, std::string_view, int>);               // a text that is no pointer, and a number
static_assert(publishes<Server, char const (&)[4], int, int>);         // three operands: no `publish(data, size)`
static_assert(publishes<Client> && publishes<Client, std::string_view, std::string_view>);
static_assert(publishes<OwnWriter> && publishes<OwnWriter, std::string_view, std::string_view>);

// A pointer to `char` and an integer read as the transport's `publish(data, size)`: REFUSED at compile time, whatever
// the pointer and the integer are -- never the two operands "abc3".
static_assert(!publishes<Server, char const (&)[4], int>);           // publish("abc", 3)
static_assert(!publishes<Server, char const (&)[4], std::size_t>);   // publish("abc", std::size_t{3})
static_assert(!publishes<Server, char const *, std::size_t>);        // publish(text.data(), text.size())
static_assert(!publishes<Server, char const *&, std::size_t &>);     // publish(data, size), two lvalues
static_assert(!publishes<Server, char const *const &, int const &>); // ... two lvalues that are const
static_assert(!publishes<Server, char *, int>);                      // a pointer to char that is not const
static_assert(!publishes<Server, char (&)[8], unsigned int>);        // a buffer and its length
static_assert(!publishes<Server, char const *, unsigned char>);      // a length of one octet
static_assert(!publishes<Server, char const *, signed char>);        // ... signed
static_assert(!publishes<Server, char const *, std::uint8_t>);       // ... as the fixed-width types spell them
static_assert(!publishes<Server, char const *, std::int8_t>);
static_assert(!publishes<Server, char const *, short>);
static_assert(!publishes<Server, char const *, long long>);
static_assert(!publishes<Server, char const *, std::uint16_t>);  // ... what `wchar_t` IS under MSVC's `/Zc:wchar_t-`
static_assert(!publishes<Server, char const *, octets_t>);       // an unscoped enumeration
static_assert(!publishes<Server, char const *, small_octets_t>); // ... whose underlying type is `char`: a count all the same
static_assert(!publishes<Client, char const (&)[4], int>);
static_assert(!publishes<Client, char const *, std::size_t>);
static_assert(!publishes<Client, char const *, std::uint8_t>);
static_assert(!publishes<OwnWriter, char const (&)[4], int>);
static_assert(!publishes<OwnWriter, char const *, std::size_t>);
static_assert(!publishes<OwnWriter, char const *, std::int8_t>);

// A CHARACTER or a `bool` is no count of octets: a text and its protocol's end byte, a text
// and a separator, a text and a flag are two OPERANDS -- on a datagram object as on a stream's, which compiled the same
// line all along (a count that is any integral type -- a mutant -- refuses the three).
static_assert(publishes<Server, char const (&)[5], char const &>); // publish("PONG", Protocol::end)
static_assert(publishes<Server, char const *, char>);              // publish(text.c_str(), '\n')
static_assert(publishes<Server, char const (&)[4], bool>);         // publish("on=", true)
static_assert(publishes<Server, char *, char>);                    // a buffer and a character
// The other character types read as none either -- where the dialect has them as TYPES:
// `wchar_t` is `unsigned short` under MSVC's `/Zc:wchar_t-`, a count (refused above as `std::uint16_t`), and `char8_t`
// is no keyword under `-fno-char8_t` / `/Zc:char8_t-`. This binary is built in the tree's dialect alone; the same
// assertions are compiled in the other dialects by udp/dialects/dialects.cpp, with every tree.
static_assert(publishes<Server, char const *, wchar_t> == !std::is_same_v<wchar_t, unsigned short>);
#ifdef __cpp_char8_t
static_assert(publishes<Server, char const *, char8_t>);
#endif
static_assert(publishes<Server, char const *, char16_t>);
static_assert(publishes<Server, char const *, char32_t>);
static_assert(publishes<Client, char const (&)[5], char const &>);
static_assert(publishes<Client, char const *, char>);
static_assert(publishes<Client, char const (&)[4], bool>);
static_assert(publishes<OwnWriter, char const (&)[5], char const &>);
static_assert(publishes<OwnWriter, char const *, char>);
static_assert(publishes<OwnWriter, char const (&)[4], bool>);
static_assert(publishes<Lines, char const (&)[5], decltype((Lines::Protocol::end))>); // the line itself, with the protocol's own member
static_assert(publishes<qb::io::async::io<Server>, char const (&)[5], char const &>); // ... and through the async base named
// ... and through the async base named, which compiles the pair as two operands without the refusal.
static_assert(!publishes<qb::io::async::io<Server>, char const (&)[4], int>);
static_assert(!publishes<qb::io::async::output<Unspelled>, char const *, std::size_t>);
static_assert(publishes<qb::io::async::output<Unspelled>, std::string_view, int>);

// The transport's own is the transport's: named, it takes the pair.
static_assert(publishes<qb::io::transport::udp, char const (&)[4], int>);
static_assert(publishes<qb::io::transport::udp, char const *, std::size_t>);

// A class that writes no using-declaration: the name is ambiguous, whatever the arguments.
static_assert(!publishes<Unspelled>);
static_assert(!publishes<Unspelled, std::string_view>);
static_assert(!publishes<Unspelled, char const *, std::size_t>);

// A stream object publishes a pointer to `char` and an integer as it did: two operands -- and a text and a character.
static_assert(publishes<Stream, char const (&)[4], int>);
static_assert(publishes<Stream, char const *, std::size_t>);
static_assert(publishes<Stream, char const (&)[5], char const &>);

/// The loop, run until `done()` or the budget.
template <typename Done>
[[nodiscard]] bool
pump_until(Done &&done, std::chrono::milliseconds budget = 5000ms) {
    const auto deadline = steady::now() + budget;
    while (!done()) {
        if (steady::now() >= deadline)
            return false;
        qb::io::async::run(EVRUN_NOWAIT);
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

/// What `receiver` reads within `budget`: the datagram's octets, or "<nothing>" -- and its input emptied for the next.
[[nodiscard]] inline std::string
datagram_within(qb::io::transport::udp &receiver, std::chrono::milliseconds budget) {
    const auto deadline = steady::now() + budget;
    do {
        if (qb::io::socket::handle_read_ready(receiver.transport().native_handle(), 5ms) > 0) {
            const int   got = receiver.read();
            std::string out = got < 0 ? std::string("<error>") : std::string(receiver.in().begin(), receiver.pendingRead());
            receiver.in().reset();
            return out;
        }
    } while (steady::now() < deadline);
    return "<nothing>";
}

/// `object`, started with `peer` its destination, spells every text, and `peer` reads `expected`: one datagram a
/// spelling, in order, and nothing after them.
template <typename Object>
void
each_spelling_is_one_datagram(Object &object, qb::io::transport::udp &peer, std::vector<std::string> const &expected) {
    object.setDestination(qb::io::endpoint().as_in("127.0.0.1", peer.transport().local_endpoint().port()));
    object.spell_every_text();
    EXPECT_TRUE(pump_until([&] { return static_cast<qb::io::transport::udp &>(object).pendingWrite() == 0u; }, 5s))
        << "what the spellings queued never left";
    for (auto const &datagram : expected)
        EXPECT_EQ(datagram_within(peer, 5s), datagram);
    EXPECT_EQ(datagram_within(peer, 200ms), "<nothing>") << "a datagram followed";
    EXPECT_TRUE(object.is_connected());
}

} // namespace datagram_spellings_test

using namespace datagram_spellings_test;

// The spellings of the texts in a server's own members: each is one datagram (a build that fails, the
// using-declaration gone -- the name ambiguous at each line of `spell_every_text()`).
TEST(UdpDatagramSpellings, AServersOwnMembersPublishThroughEverySpellingTheTextsGive) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_TRUE(peer.transport().init());
        ASSERT_EQ(peer.transport().bind_v4(0, "127.0.0.1"), 0);
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        each_spelling_is_one_datagram(server, peer, {"abc", "de", "fg", "h", "i", "jk", "no!", "on=1", "lm"});
    }
    qb::io::async::listener::current.clear();
}

TEST(UdpDatagramSpellings, AStandalonePublishUsesTheTransportsPendingWrite) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_TRUE(peer.transport().init());
        ASSERT_EQ(peer.transport().bind_v4(0, "127.0.0.1"), 0);
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(qb::io::endpoint().as_in("127.0.0.1", peer.transport().local_endpoint().port()));

        server.publish(std::string_view{"outside"}); // no dispatch and no explicit ready_to_write()
        EXPECT_TRUE(pump_until([&] { return static_cast<qb::io::transport::udp &>(server).pendingWrite() == 0u; }, 5s));
        EXPECT_EQ(datagram_within(peer, 5s), "outside");
    }
    qb::io::async::listener::current.clear();
}

// An operand goes to the transport's datagram, and to no other output the class may name.
TEST(UdpDatagramSpellings, AWritersOwnOutputTakesNothingOfWhatItsTransportSends) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_TRUE(peer.transport().init());
        ASSERT_EQ(peer.transport().bind_v4(0, "127.0.0.1"), 0);
        Mirroring writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        writer.setDestination(qb::io::endpoint().as_in("127.0.0.1", peer.transport().local_endpoint().port()));
        writer << std::string_view{"to "} << std::string_view{"the peer"};
        writer.publish() << std::string_view{"again"};
        EXPECT_EQ(writer.mirrored(), 0u) << "an operand went to the application's own output";
        EXPECT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u; }, 5s));
        EXPECT_EQ(datagram_within(peer, 5s), "to the peer");
        EXPECT_EQ(datagram_within(peer, 5s), "again");
    }
    qb::io::async::listener::current.clear();
}

// The cap is met by the transport's queue: a queue AT its cap refuses the next operand even where the datagram's padding
// has room for it, and the object ends for it. This server has a member of its own by the name of the bound.
TEST(UdpDatagramSpellings, TheWriteCapIsMetByTheTransportsQueue) {
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        auto &transport = static_cast<qb::io::transport::udp &>(server);
        server.setDestination(server.transport().local_endpoint());

        qb::io::transport::udp one; // the room a datagram of one octet takes in a queue
        one.out() << 'a';
        const auto room = one.pendingWrite();
        one.out() << 'b';
        ASSERT_EQ(one.pendingWrite(), room) << "the case proves nothing: a second octet does not fit in the padding";

        transport.set_max_write_buffer_size(room);
        server.publish('a') << 'b';
        EXPECT_EQ(server.disconnection_reason(), static_cast<int>(qb::io::async::event::disconnect_reason::buffer_overflow));
        EXPECT_EQ(transport.pendingWrite(), 0u) << "the datagram whose operand was refused is cut whole";
    }
    qb::io::async::listener::current.clear();
}

// An expression that unwinds asks the loop for what another seal completed of it, by the transport's queue.
TEST(UdpDatagramSpellings, AnUnwoundExpressionAsksForWhatItsTransportStillQueues) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_TRUE(peer.transport().init());
        ASSERT_EQ(peer.transport().bind_v4(0, "127.0.0.1"), 0);
        const auto to = qb::io::endpoint().as_in("127.0.0.1", peer.transport().local_endpoint().port());
        Server     server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        server.setDestination(to);
        auto &transport = static_cast<qb::io::transport::udp &>(server);

        try {
            auto &&datagram = server.publish();
            datagram << std::string_view{"whole"};
            static_cast<void>(transport.publish_to(to, "next", 4)); // seals it, and asks nothing of the loop
            throw 1;
        } catch (int) {
        }
        EXPECT_TRUE(pump_until([&] { return transport.pendingWrite() == 0u; }, 5s)) << "nothing asked for what stayed queued";
        EXPECT_EQ(datagram_within(peer, 5s), "whole");
        EXPECT_EQ(datagram_within(peer, 5s), "next");
    }
    qb::io::async::listener::current.clear();
}

// A line in a member of a server of lines: `publish("PONG", Protocol::end)` -- the protocol's end byte is
// a `char` -- is ONE datagram of two operands, as `*this << "PING" << Protocol::end` is (a build that fails where any
// integral type is a count: the deleted overload).
TEST(UdpDatagramSpellings, ATextAndItsProtocolsEndByteAreOneDatagramOfTwoOperands) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_TRUE(peer.transport().init());
        ASSERT_EQ(peer.transport().bind_v4(0, "127.0.0.1"), 0);
        Lines server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        each_spelling_is_one_datagram(server, peer, {"PONG\n", "PING\n", "line\n"});
    }
    qb::io::async::listener::current.clear();
}

// Where `qb::io` is in scope, `transport::udp::publish(data, size)` IS the transport's -- the name
// before `::` is a namespace's, never the member function's: `size` octets at `data`, one datagram (a BUILD witness of
// the reason the texts give for spelling it from `qb::` everywhere else; on every compiler of the matrix).
TEST(UdpDatagramSpellings, TheTransportsPublishSpelledShortWhereItsNamespaceIsInScope) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_TRUE(peer.transport().init());
        ASSERT_EQ(peer.transport().bind_v4(0, "127.0.0.1"), 0);
        InScope server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();
        each_spelling_is_one_datagram(server, peer, {"lm"});
    }
    qb::io::async::listener::current.clear();
}

// The same in a client's (a mutant holds it too).
TEST(UdpDatagramSpellings, AClientsOwnMembersPublishThroughEverySpellingTheTextsGive) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_TRUE(peer.transport().init());
        ASSERT_EQ(peer.transport().bind_v4(0, "127.0.0.1"), 0);
        Client client;
        ASSERT_EQ(client.transport().bind_v4(0, "127.0.0.1"), 0);
        client.start();
        each_spelling_is_one_datagram(client, peer, {"abc", "d", "no!", "xy", "ef"});
    }
    qb::io::async::listener::current.clear();
}

// And in an application's own class over `async::output<>` and the transport, which writes the using-declaration
// itself.
TEST(UdpDatagramSpellings, AnApplicationsOwnClassBringsItsBasesPublishIntoItsScope) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_TRUE(peer.transport().init());
        ASSERT_EQ(peer.transport().bind_v4(0, "127.0.0.1"), 0);
        OwnWriter writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        each_spelling_is_one_datagram(writer, peer, {"abc", "d", "on=0", "xy", "ef"});
    }
    qb::io::async::listener::current.clear();
}

// A name bound to what a chain returned past its second operand holds the datagram: 3.3.0's octets for `auto &&r =
// object << a << b; r << c;`. A `<<` that returned a reference to the temporary left the name to a datagram that had ended.
TEST(UdpDatagramSpellings, ANameBoundPastASecondOperandHoldsTheDatagram) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_TRUE(peer.transport().init());
        ASSERT_EQ(peer.transport().bind_v4(0, "127.0.0.1"), 0);
        KeptByName writer;
        ASSERT_TRUE(writer.transport().init());
        writer.start();
        each_spelling_is_one_datagram(writer, peer, {"abc", "defghi", "jk", "lm"});
    }
    qb::io::async::listener::current.clear();
}

namespace datagram_spellings_test {
/// Declared, never defined: `holds<never_defined>` can be NAMED, and cannot be completed.
struct never_defined;
template <typename T>
struct holds {
    T value;
};
/// A write-only datagram object over an argument it only names.
template <typename Tag>
class NamesItsArgument
    : public qb::io::async::output<NamesItsArgument<Tag>>
    , public qb::io::transport::udp {};
} // namespace datagram_spellings_test

// A write-only object of a class template whose argument cannot be instantiated -- the class only names it --
// compiles, as it does with 3.3.0, and its loop writes what it queued beyond one datagram. This file compiling is the
// witness: a call the write pass made with the object to a function template of the library, written bare, had the
// name looked up in the namespaces and classes of the object's template arguments too, which completes them --
// "field has incomplete type", in the library's header.
TEST(UdpDatagramSpellings, AWriteOnlyObjectOverAnArgumentItOnlyNamesCompilesAndWrites) {
    qb::io::async::init();
    {
        qb::io::udp::socket peer;
        ASSERT_TRUE(peer.init(AF_INET));
        ASSERT_EQ(peer.bind(qb::io::endpoint().as_in("127.0.0.1", 0)), 0);
        ASSERT_EQ(peer.set_nonblocking(true), 0);
        NamesItsArgument<holds<never_defined>> writer;
        ASSERT_TRUE(writer.transport().init(AF_INET));
        writer.setDestination(qb::io::endpoint().as_in("127.0.0.1", peer.local_endpoint().port()));
        writer.start();
        for (int datagram = 0; datagram < 3; ++datagram) {
            ASSERT_TRUE(writer.qb::io::transport::udp::publish("x", 1));
        }
        writer.ready_to_write();
        std::size_t      arrived = 0;
        char             octet[8];
        qb::io::endpoint from;
        EXPECT_TRUE(pump_until(
            [&] {
                while (peer.read(octet, sizeof(octet), from) > 0)
                    ++arrived;
                return arrived >= 3u;
            },
            2000ms));
        EXPECT_EQ(arrived, 3u);
        EXPECT_EQ(writer.pendingWrite(), 0u);
    }
    qb::io::async::listener::current.clear();
}

namespace datagram_spellings_test {
/// As `NamesItsArgument`, and it publishes through the object: to `publish()`, by its own `<<` chained, and by a chain
/// on what `publish()` returned.
template <typename Tag>
class ChainsOverItsArgument
    : public qb::io::async::output<ChainsOverItsArgument<Tag>>
    , public qb::io::transport::udp {
public:
    void
    write_each_way() {
        this->qb::io::async::output<ChainsOverItsArgument>::publish(std::string_view("a"), '1');
        this->operator<<(std::string_view("b")) << '2';
        this->qb::io::async::output<ChainsOverItsArgument>::publish('c') << std::string_view("3");
    }
};
} // namespace datagram_spellings_test

// The same object publishing through its bases -- `publish()`, its own `<<` chained, a chain on what `publish()`
// returned -- compiles too, and each expression is one datagram. The builder those return is a class NESTED in a
// template, not a specialization itself: a `<<` on it looks for operators among the namespaces and classes of the
// builder, its enclosing class and its bases, and not among those of the object's own template arguments, which a
// lookup would have to complete.
TEST(UdpDatagramSpellings, AnObjectOverAnArgumentItOnlyNamesPublishesAndChains) {
    qb::io::async::init();
    {
        qb::io::transport::udp peer;
        ASSERT_TRUE(peer.transport().init(AF_INET));
        ASSERT_EQ(peer.transport().bind_v4(0, "127.0.0.1"), 0);
        ASSERT_EQ(peer.transport().set_nonblocking(true), 0);
        ChainsOverItsArgument<holds<never_defined>> writer;
        ASSERT_TRUE(writer.transport().init(AF_INET));
        writer.setDestination(qb::io::endpoint().as_in("127.0.0.1", peer.transport().local_endpoint().port()));
        writer.start();
        writer.write_each_way();
        EXPECT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u; }, 2000ms));
        EXPECT_EQ(datagram_within(peer, 1000ms), "a1");
        EXPECT_EQ(datagram_within(peer, 1000ms), "b2");
        EXPECT_EQ(datagram_within(peer, 1000ms), "c3");
        EXPECT_EQ(datagram_within(peer, 100ms), "<nothing>");
    }
    qb::io::async::listener::current.clear();
}

namespace datagram_spellings_test {
/// A datagram transport of a program's own, as 3.3.0 let one be written -- each read is one datagram, a queue and a
/// `write()` of its own --, with a member under EVERY name the async layer asks of qb's `transport::udp`, each of a
/// type that would answer, and each counting its calls: none of them is the library's to call.
struct ItsOwnTransport : qb::io::stream<qb::io::udp::socket> {
    static constexpr bool has_reset_on_pending_read = true;
    struct answer {
        bool taken  = true;
        bool capped = false;
    };
    struct queue : qb::allocator::pipe<char> {
        int *asked = nullptr;
        answer
        append(char) noexcept {
            ++*asked;
            return {};
        }
    };
    ItsOwnTransport() noexcept {
        _queue.asked = &asked;
    }

    qb::io::endpoint to;
    int              writes      = 0;
    mutable int      asked       = 0;
    int              _write_pass = 0, _head_tries = 0;

    [[nodiscard]] queue &
    out() noexcept {
        return _queue;
    }
    [[nodiscard]] std::size_t
    pendingWrite() const noexcept {
        return _queue.size();
    }
    [[nodiscard]] bool
    head_writes_on() const noexcept { // the program's: whether its head goes to every replica
        ++asked;
        return true;
    }
    [[nodiscard]] bool
    kept_head_may_leave() const noexcept {
        ++asked;
        return true;
    }
    [[nodiscard]] queue &
    out_as_it_stands() noexcept {
        ++asked;
        return _queue;
    }
    void
    seal_datagram() noexcept {
        ++asked;
    }
    [[nodiscard]] bool
    datagram_begun() const noexcept {
        ++asked;
        return true;
    }
    void
    cut_datagram() noexcept {
        ++asked;
    }
    [[nodiscard]] bool
    begins_past_the_cap() const noexcept {
        ++asked;
        return true;
    }
    [[nodiscard]] std::size_t
    datagram_place() const noexcept {
        ++asked;
        return 0;
    }
    [[nodiscard]] int
    write() noexcept {
        ++writes;
        const int sent = transport().write(_queue.begin(), _queue.size(), to);
        _queue.reset();
        return sent;
    }

private:
    queue _queue;
};
struct ItsOwnObject
    : ItsOwnTransport
    , qb::io::async::output<ItsOwnObject> {};

/// A datagram transport of a program's own with NO member of a new name: three-octet records, and a `write()` that
/// sends one of them a call, or answers an error of its own.
struct Records : qb::io::stream<qb::io::udp::socket> {
    static constexpr bool has_reset_on_pending_read = true;
    qb::io::endpoint      to;
    int                   writes = 0;
    int                   answer = 0; ///< Below zero: what `write()` answers, sending nothing.
    [[nodiscard]] int
    write() noexcept {
        ++writes;
        if (answer < 0)
            return answer;
        const int sent = transport().write(out().begin(), 3, to);
        out().free_front(3);
        if (pendingWrite() == 0)
            out().reset();
        return sent;
    }
};
struct RecordsObject
    : Records
    , qb::io::async::output<RecordsObject> {
    int ended = 0;
    void
    on(qb::io::async::event::disconnected &&) {
        ++ended;
    }
};

/// A stream object whose class has a member under the name the async layer asks of the datagram transport for the
/// output it names for refused operands.
struct StreamWithThatName
    : qb::io::transport::tcp
    , qb::io::async::io<StreamWithThatName> {
    int own = 0;
    [[nodiscard]] qb::allocator::pipe<char> &
    out_as_it_stands() noexcept {
        ++own;
        return out();
    }
};

// What the async layer asks of a datagram transport it asks of `transport::udp`, the base of the object's class, and
// of nothing else: a class of the program's own is no datagram object of qb's for its members' names and types.
static_assert(!qb::io::async::detail::answers_what_it_took<ItsOwnObject>);
static_assert(!qb::io::async::detail::asks_write_passes<ItsOwnObject>);
static_assert(!qb::io::async::detail::built_on_the_datagram_transport<ItsOwnObject>);
static_assert(qb::io::async::detail::built_on_the_datagram_transport<Server>);
static_assert(qb::io::async::detail::built_on_the_datagram_transport<Client>);
} // namespace datagram_spellings_test

// A datagram transport a program wrote for 3.3.0 gets 3.3.0's from the library, whatever members it has: one
// `publish()` onto its own queue, one `write()` of its own at the loop's next iteration, one datagram -- and not one
// of its members is called for a question the library asks of its own transport. (Asked of the object where its class
// was not built on `transport::udp`, each question was answered by the member of that name: this class took the
// datagram builder's path and its write pass.)
TEST(UdpDatagramSpellings, ATransportOfTheProgramsOwnIsAskedNothingUnderTheDatagramTransportsNames) {
    qb::io::async::init();
    {
        qb::io::udp::socket peer;
        ASSERT_TRUE(peer.init(AF_INET));
        ASSERT_EQ(peer.bind(qb::io::endpoint().as_in("127.0.0.1", 0)), 0);
        ASSERT_EQ(peer.set_nonblocking(true), 0);
        ItsOwnObject object;
        object.to = peer.local_endpoint();
        ASSERT_TRUE(object.transport().init(AF_INET));
        object.start();
        static_cast<void>(object.qb::io::async::output<ItsOwnObject>::publish("one"));
        qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_EQ(object.writes, 1) << "one publish, one iteration of the loop: one write() of the program's";
        EXPECT_EQ(object.asked, 0) << "a member of the program's answered a question of the library's";
        char             octets[8];
        qb::io::endpoint from;
        int              got = -1;
        EXPECT_TRUE(pump_until([&] { return (got = peer.read(octets, sizeof(octets), from)) > 0; }, 2000ms));
        EXPECT_EQ(std::string(octets, got > 0 ? static_cast<std::size_t>(got) : 0u), "one");
        EXPECT_EQ(object.writes, 1);
        EXPECT_EQ(object.asked, 0);
    }
    qb::io::async::listener::current.clear();
}

// The same holds of a transport with no member of a new name: `has_reset_on_pending_read` is 3.3.0's trait, and says
// what it said -- each read is one datagram. Its `write()` is called once a writability, however much it left queued
// (the write pass of qb's own datagram transport would call it on, up to its budget, in the same iteration).
TEST(UdpDatagramSpellings, ATransportOfTheProgramsOwnHasItsWriteCalledOnceAWritability) {
    qb::io::async::init();
    {
        qb::io::udp::socket peer;
        ASSERT_TRUE(peer.init(AF_INET));
        ASSERT_EQ(peer.bind(qb::io::endpoint().as_in("127.0.0.1", 0)), 0);
        ASSERT_EQ(peer.set_nonblocking(true), 0);
        RecordsObject object;
        object.to = peer.local_endpoint();
        ASSERT_TRUE(object.transport().init(AF_INET));
        object.start();
        static_cast<void>(object.qb::io::async::output<RecordsObject>::publish("one"));
        static_cast<void>(object.qb::io::async::output<RecordsObject>::publish("two"));
        qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_EQ(object.writes, 1) << "two records queued, one iteration of the loop: one write() of the program's";
        EXPECT_TRUE(pump_until([&] { return object.pendingWrite() == 0u; }, 2000ms));
        EXPECT_EQ(object.writes, 2);
        EXPECT_EQ(object.ended, 0);
    }
    qb::io::async::listener::current.clear();
}

// And an answer of its `write()` below zero is an error, which ends the object, whatever the value: -3 is
// `ErrDatagramDropped` for qb's own transport alone, where it says a datagram was retired and the queue goes on.
TEST(UdpDatagramSpellings, AnAnswerBelowZeroOfAProgramsOwnWriteEndsItsObject) {
    qb::io::async::init();
    {
        RecordsObject object;
        object.answer = -3;
        ASSERT_TRUE(object.transport().init(AF_INET));
        object.start();
        static_cast<void>(object.qb::io::async::output<RecordsObject>::publish("one"));
        qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_EQ(object.writes, 1);
        EXPECT_EQ(object.ended, 1) << "the program's error was read as a datagram dropped";
        qb::io::async::run(EVRUN_NOWAIT);
        qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_EQ(object.writes, 1) << "its write() was called again after its error";
    }
    qb::io::async::listener::current.clear();
}

// A stream object's own `out_as_it_stands()` is never called: a publish its end refuses names the object's `out()`,
// as in 3.3.0.
TEST(UdpDatagramSpellings, AStreamObjectsOwnMemberUnderTheTransportsNameIsNeverCalled) {
    qb::io::async::init();
    {
        StreamWithThatName object;
        object.disconnect();
        static_cast<void>(object.qb::io::async::io<StreamWithThatName>::publish("x")); // refused: the object ends
        EXPECT_EQ(object.own, 0);
    }
    qb::io::async::listener::current.clear();
}

namespace datagram_spellings_test {
using bytes = qb::allocator::pipe<char>;

/// Operands of a program's own, by how each is written into a datagram.
namespace operands {
/// Its `<<` is a plain function onto the pipe.
struct Own {
    int v;
};
inline bytes &
operator<<(bytes &pipe, Own const &operand) {
    return pipe << 'o' << std::to_string(operand.v);
}
/// Move-only, taken by its `<<` onto the pipe.
struct Moved {
    std::string text;
    explicit Moved(char const *from)
        : text(from) {}
    Moved(Moved &&)      = default;
    Moved(Moved const &) = delete;
};
inline bytes &
operator<<(bytes &pipe, Moved &&operand) {
    const std::string taken = std::move(operand.text);
    return pipe << taken;
}
/// Its `<<` writes half of itself, then throws.
struct Throws {};
inline bytes &
operator<<(bytes &pipe, Throws const &) {
    pipe << "half";
    throw std::runtime_error("operand");
}
/// Its `<<` is a template over ANY stream, written in two pieces: what a program writes for `std::ostream` too.
struct Any {
    int v;
};
template <typename Stream>
Stream &
operator<<(Stream &stream, Any const &operand) {
    stream << 'y';
    stream << std::to_string(operand.v);
    return stream;
}
/// As `Any`, written the usual way: one chain, returned.
struct One {
    int v;
};
template <typename Stream>
Stream &
operator<<(Stream &stream, One const &operand) {
    return stream << 'y' << std::to_string(operand.v);
}
/// As `Any`, for rvalues.
struct Twice {
    int v;
};
template <typename Stream>
Stream &
operator<<(Stream &stream, Twice &&operand) {
    stream << 't';
    stream << std::to_string(operand.v);
    return stream;
}
/// As `Any`, and its `<<` returns nothing.
struct Mute {
    int v;
};
template <typename Stream>
void
operator<<(Stream &stream, Mute const &operand) {
    stream << 'm';
    stream << std::to_string(operand.v);
}
/// Written by a specialisation of the pipe's `put<>`.
struct Put {
    int v;
};
} // namespace operands

/// A write-only datagram object, its destination set once.
class WritesOperands
    : public qb::io::async::output<WritesOperands>
    , public qb::io::transport::udp {
public:
    using qb::io::async::output<WritesOperands>::publish; // the object's, not the transport's raw one
    explicit WritesOperands(unsigned short port) {
        EXPECT_TRUE(transport().init(AF_INET));
        EXPECT_EQ(transport().set_nonblocking(true), 0);
        setDestination(qb::io::endpoint().as_in("127.0.0.1", port));
        start();
    }
};

/// What `writer` queued, as `peer` reads it: one text a DATAGRAM, in order -- the octets and the boundaries.
[[nodiscard]] inline std::vector<std::string>
datagrams_of(WritesOperands &writer, qb::io::transport::udp &peer) {
    EXPECT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u; }, 2000ms)) << "what was queued never left";
    std::vector<std::string> read;
    for (std::string datagram = datagram_within(peer, 1000ms); datagram != "<nothing>"; datagram = datagram_within(peer, 100ms))
        read.push_back(std::move(datagram));
    return read;
}
using wire = std::vector<std::string>;

/// The fixture of the operand cases: a peer that reads, and the object that writes to it.
class UdpDatagramOperands : public ::testing::Test {
protected:
    void
    SetUp() override {
        qb::io::async::init();
        ASSERT_TRUE(peer.transport().init(AF_INET));
        ASSERT_EQ(peer.transport().bind_v4(0, "127.0.0.1"), 0);
        ASSERT_EQ(peer.transport().set_nonblocking(true), 0);
        writer.emplace(peer.transport().local_endpoint().port());
    }
    void
    TearDown() override {
        writer.reset();
        qb::io::async::listener::current.clear();
    }
    [[nodiscard]] wire
    sent() {
        return datagrams_of(*writer, peer);
    }
    qb::io::transport::udp        peer;
    std::optional<WritesOperands> writer;
};
} // namespace datagram_spellings_test

template <>
inline qb::allocator::pipe<char> &
qb::allocator::pipe<char>::put<datagram_spellings_test::operands::Put>(datagram_spellings_test::operands::Put const &operand) {
    return *this << 'p' << std::to_string(operand.v);
}

// The cases below: what one publish expression over a datagram object puts on the wire, by kind of operand -- the
// OCTETS and the BOUNDARIES, which a peer sees. 3.3.0 sends the same datagrams for every shape that names its answer
// here; where it does not, the case says so.

// Operands of qb's own, of every kind `publish()` takes: one datagram, in order.
TEST_F(UdpDatagramOperands, OperandsOfQbsOwnAreOneDatagramInOrder) {
    std::string            text  = "bb";
    const std::string      fixed = "cb";
    const std::string_view view  = "vv";
    writer->publish("aa", text, fixed, view, 'd', std::string("rr"), "zz");
    EXPECT_EQ(sent(), (wire{"aabbcbvvdrrzz"}));
    writer->publish() << text << '>'; // no operand begins the datagram, the chain fills it
    EXPECT_EQ(sent(), (wire{"bb>"}));
}

// Pipes as operands -- const, not const, an rvalue --, to `publish()`, in a chain on the object, on what `publish()`
// returned and on a builder held by name: each is put whole, where it stands.
TEST_F(UdpDatagramOperands, PipesAreOperandsWhereverTheyStand) {
    bytes queue;
    queue << "Q";
    const bytes fixed = [] {
        bytes made;
        made << "C";
        return made;
    }();
    const auto made = [] {
        bytes one;
        one << "R";
        return one;
    };
    writer->publish('<', fixed, queue, made(), '>');
    EXPECT_EQ(sent(), (wire{"<CQR>"}));
    *writer << fixed << '|' << fixed;
    EXPECT_EQ(sent(), (wire{"C|C"}));
    writer->publish(fixed) << fixed;
    EXPECT_EQ(sent(), (wire{"CC"}));
    *writer << '<' << queue << fixed << made() << '>';
    EXPECT_EQ(sent(), (wire{"<QCR>"}));
    writer->publish(queue) << queue << fixed << made();
    EXPECT_EQ(sent(), (wire{"QQCR"}));
    {
        const operands::Any any{4};
        auto              &&held = writer->publish('n');
        held << queue << fixed << made();
        held << any << queue;
    }
    EXPECT_EQ(sent(), (wire{"nQCRy4Q"}));
}

// Operands a program writes onto the PIPE: by its own `<<` (a const one, an rvalue, a move-only one, first or
// between others) and by a specialisation of `put<>`.
TEST_F(UdpDatagramOperands, OperandsWrittenOntoThePipeByTheProgramAreInTheirDatagram) {
    const operands::Own fixed{2};
    std::string         text = "bb";
    writer->publish('<', fixed, operands::Own{5}, fixed, '>');
    EXPECT_EQ(sent(), (wire{"<o2o5o2>"}));
    writer->publish(fixed, operands::Own{3}); // the program's operand first
    EXPECT_EQ(sent(), (wire{"o2o3"}));
    *writer << '<' << text << fixed << '>';
    EXPECT_EQ(sent(), (wire{"<bbo2>"}));
    writer->publish('<') << text << fixed << '>';
    EXPECT_EQ(sent(), (wire{"<bbo2>"}));
    const operands::Put constant{6};
    operands::Put       variable{7};
    writer->publish('<', constant, '|', variable, '|', operands::Put{8}, '>');
    EXPECT_EQ(sent(), (wire{"<p6|p7|p8>"}));
    operands::Moved moved("mm");
    writer->publish('<', std::move(moved), operands::Moved("nn"), '>');
    EXPECT_EQ(sent(), (wire{"<mmnn>"}));
    EXPECT_TRUE(moved.text.empty()) << "the move-only operand was copied";
}

// An operand whose `<<` is the program's own template over ANY stream, written in several pieces: the pieces are put
// into the datagram of the expression the operand stands in -- to `publish()`, in a chain on the object and on what
// `publish()` returned --, const or not, an rvalue, and one whose `<<` returns nothing. (The builder's own `<<` is a
// member of a BASE of it, so the program's template is the better match for it as it is for the object, and the
// program's operator is given the builder: what it writes goes where the expression writes.)
TEST_F(UdpDatagramOperands, AnOperandWrittenByATemplateOverAnyStreamIsInTheDatagramOfItsExpression) {
    const operands::Any fixed{4};
    writer->publish('<', fixed, '>');
    EXPECT_EQ(sent(), (wire{"<y4>"}));
    *writer << '<' << fixed << '>';
    EXPECT_EQ(sent(), (wire{"<y4>"}));
    writer->publish('<') << fixed << '>';
    EXPECT_EQ(sent(), (wire{"<y4>"}));
    const operands::Mute mute{6};
    writer->publish('<') << mute;
    EXPECT_EQ(sent(), (wire{"<m6"}));
    writer->publish(fixed); // alone, to publish(): one datagram
    EXPECT_EQ(sent(), (wire{"y4"}));
    const operands::One chain{4}; // written as one returned chain: the same, wherever it stands
    *writer << '<' << chain << '>';
    EXPECT_EQ(sent(), (wire{"<y4>"}));
    writer->publish('<', chain, '>');
    EXPECT_EQ(sent(), (wire{"<y4>"}));
    writer->publish('<') << chain << '>';
    EXPECT_EQ(sent(), (wire{"<y4>"}));
}

// The same operand FIRST on the object, its operator written as ONE returned chain (`return stream << a << b;`): the
// program's template is chosen over the object's own `<<`, with the OBJECT for its stream, and its chain is one
// publish expression of the object -- one datagram, as 3.3.0 sent. What the chain returns, the datagram being built,
// converts to the object the operator must return: without that the operator did not compile for a datagram object.
TEST_F(UdpDatagramOperands, AnOperandWrittenAsOneReturnedChainFirstOnTheObjectIsOneDatagram) {
    const operands::One chain{4};
    *writer << chain;
    EXPECT_EQ(sent(), (wire{"y4"}));
    WritesOperands &object = *writer << "ab" << 'c'; // 3.3.0's `<<` returned the object: bound as one, it is
    EXPECT_EQ(&object, &*writer);
    EXPECT_EQ(sent(), (wire{"abc"}));
}

// The same operand FIRST on the object, its operator written as STATEMENTS on its stream: the program's template is
// chosen over the object's own `<<` (an exact match of the object against a conversion to its base), with the OBJECT
// for its stream, and what it writes there are statements of the object. The octets arrive whole and in order. Their
// BOUNDARIES are not asserted here: 3.3.0 sent them as one datagram, and here each statement of the operator is one
// -- a difference a peer sees, brought back for a ruling and not written as a rule by this case.
TEST_F(UdpDatagramOperands, AnOperandWrittenByATemplateOverAnyStreamFirstOnTheObjectArrivesWholeAndInOrder) {
    const operands::Any  fixed{4};
    const operands::Mute mute{6};
    *writer << fixed;
    std::string arrived;
    for (auto const &datagram : sent())
        arrived += datagram;
    EXPECT_EQ(arrived, "y4");
    *writer << mute;
    arrived.clear();
    for (auto const &datagram : sent())
        arrived += datagram;
    EXPECT_EQ(arrived, "m6");
}

// An operand that throws in the middle of an expression: the datagram is cut and sealed -- nothing of it leaves, not
// the operands before it either --, the throw reaches the caller, and the next expression's datagram leaves whole.
// 3.3.0 left the first operands queued, and they left with what the next expression appended.
TEST_F(UdpDatagramOperands, AnOperandThatThrowsCutsItsDatagramAndTheNextLeavesWhole) {
    EXPECT_THROW(writer->publish("before", operands::Throws{}, "after"), std::runtime_error);
    EXPECT_EQ(sent(), (wire{}));
    writer->publish("next", 'x');
    EXPECT_EQ(sent(), (wire{"nextx"}));
    EXPECT_TRUE(writer->is_connected());
}
