/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/core/json-pipe.cpp
 * @brief `qb::allocator::pipe<char>::put<qb::json>` serialization + typed `put<T>` overloads.
 *
 * `pipe<char>::put<json>` is the framework's zero-intermediate-string JSON serializer: it walks a
 * `qb::json` (nlohmann) value and emits its wire bytes straight into the output pipe. This is a
 * pure in-memory transform — NO socket, NO event loop — so it is a strict `unit` test.
 *
 * Consolidated from:
 *   - the JSON half of system/test-uri-json.cpp (primitive/empty/composite serialization, the
 *     discarded sentinel, and the uuid json round-trip);
 *   - the `CharPipe` typed-`put<T>` case lifted out of system/test-file-operations.cpp
 *     (`CharPipeTypedPutAndStreamOutput`) — it tests `pipe`, not files, so it belongs here.
 *
 * STRENGTHENED (the headline of this file): exact-byte assertions on a 64-bit integer and a
 * non-trivial double. The historic `put<json>` bug serialized every number through
 * `get<int>`/`get<unsigned int>`/`get<float>`, which truncated int64 timestamps to 32 bits (large
 * positive values went negative) and lost double precision. We pin the *exact* serialized text for
 * INT64_MAX/MIN, a large unsigned, and a double whose value cannot survive a float round-trip — so
 * any regression to a narrowing accessor fails loudly here instead of silently on the wire.
 */

#include <concepts>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/protocol/text.h>
#include <qb/json.h> // pulls qb::json + the uuids json codec (to_json / from_json)
#include <qb/system/allocator/pipe.h>
#include <qb/uuid.h> // qb::uuid + qb::generate_random_uuid

namespace {

/// Serialize a json value through the pipe and return the emitted bytes.
std::string
pipe_json(qb::json const &value) {
    qb::allocator::pipe<char> pipe;
    pipe.put<qb::json>(value);
    return pipe.str();
}

} // namespace

// =============================================================================
// PRIMITIVE / EMPTY / COMPOSITE SERIALIZATION
// =============================================================================

/**
 * @test Scalars, empty containers, a heterogeneous array, and a nested object serialize to canonical text.
 * @brief Folded from test-uri-json.cpp::SerializesPrimitiveEmptyAndCompositeValues.
 */
TEST(JsonPipe, SerializesPrimitivesEmptyAndComposites) {
    EXPECT_EQ(pipe_json(qb::json(nullptr)), "null");
    EXPECT_EQ(pipe_json(qb::json(true)), "true");
    EXPECT_EQ(pipe_json(qb::json(false)), "false");
    EXPECT_EQ(pipe_json(qb::json(-42)), "-42");
    EXPECT_EQ(pipe_json(qb::json(42u)), "42");
    EXPECT_EQ(pipe_json(qb::json("qb")), "\"qb\"");
    EXPECT_EQ(pipe_json(qb::json::object()), "{}");
    EXPECT_EQ(pipe_json(qb::json::array()), "[]");

    const qb::json array = qb::json::array({1, "two", true, nullptr});
    EXPECT_EQ(pipe_json(array), "[1,\"two\",true,null]");

    qb::json object;
    object["array"] = array;
    object["empty"] = qb::json::object();
    object["float"] = 1.25;

    // Object key order is implementation-defined, so assert via a structural re-parse,
    // not a byte string.
    const std::string serialized = pipe_json(object);
    const qb::json    reparsed   = qb::json::parse(serialized);
    EXPECT_EQ(reparsed, object);
}

// =============================================================================
// EXACT-BYTE NUMERIC FIDELITY — locks the put<json> truncation regression
// =============================================================================

/**
 * @test A 64-bit integer serializes with its FULL precision (no narrowing to int32).
 * @brief Regression guard. `put<json>` once routed numbers through `get<int>`, truncating
 *        int64 to 32 bits — INT64_MAX wrapped to -1, large timestamps went negative. We assert
 *        the exact decimal text for the 64-bit boundaries so any narrowing reappears as a diff.
 */
TEST(JsonPipe, SerializesInt64WithoutTruncation) {
    constexpr std::int64_t  i64_max = std::numeric_limits<std::int64_t>::max(); // 9223372036854775807
    constexpr std::int64_t  i64_min = std::numeric_limits<std::int64_t>::min(); // -9223372036854775808
    constexpr std::uint64_t u64_big = 18446744073709551615ull;                  // UINT64_MAX

    EXPECT_EQ(pipe_json(qb::json(i64_max)), "9223372036854775807");
    EXPECT_EQ(pipe_json(qb::json(i64_min)), "-9223372036854775808");
    EXPECT_EQ(pipe_json(qb::json(u64_big)), "18446744073709551615");

    // A realistic millisecond timestamp (> INT32_MAX) must stay positive and exact.
    constexpr std::int64_t epoch_ms = 1750000000000ll;
    EXPECT_EQ(pipe_json(qb::json(epoch_ms)), "1750000000000");

    // And it must round-trip back to the same 64-bit value, not a truncated one.
    const qb::json reparsed = qb::json::parse(pipe_json(qb::json(epoch_ms)));
    EXPECT_EQ(reparsed.get<std::int64_t>(), epoch_ms);
}

/**
 * @test A double serializes at full double precision (no narrowing to float).
 * @brief Regression guard. `put<json>` once used `get<float>`, dropping mantissa bits. We pick a
 *        value that a float cannot represent (0.1 has no exact binary form; its double and float
 *        round-trips differ) and assert the serialized text re-parses to the SAME double bit
 *        pattern — proving the serializer kept double precision end to end.
 */
TEST(JsonPipe, SerializesDoubleWithoutPrecisionLoss) {
    const double      precise    = 0.123456789012345; // 15 significant digits — beyond float's ~7
    const std::string serialized = pipe_json(qb::json(precise));

    const qb::json reparsed = qb::json::parse(serialized);
    EXPECT_DOUBLE_EQ(reparsed.get<double>(), precise);
    // A float round-trip would have lost bits; prove the pipe did NOT take that path.
    EXPECT_NE(reparsed.get<double>(), static_cast<double>(static_cast<float>(precise)))
        << "double serialized through a float accessor would collapse to the float value";

    // Pi to full double precision survives as well.
    const double pi = 3.141592653589793;
    EXPECT_DOUBLE_EQ(qb::json::parse(pipe_json(qb::json(pi))).get<double>(), pi);
}

// =============================================================================
// DISCARDED SENTINEL + UUID ROUND-TRIP
// =============================================================================

/**
 * @test A discarded json (failed parse) serializes to the explicit `<discarded>` sentinel, and the
 *       uuid json codec round-trips.
 * @brief Folded from test-uri-json.cpp::SerializesDiscardedAndUuidRoundTrip.
 */
TEST(JsonPipe, SerializesDiscardedSentinelAndUuidRoundTrip) {
    const qb::json discarded = qb::json::parse("{", nullptr, false);
    ASSERT_TRUE(discarded.is_discarded());
    EXPECT_EQ(pipe_json(discarded), "<discarded>");

    const qb::uuid id = qb::generate_random_uuid();
    qb::json       encoded;
    uuids::to_json(encoded, id);

    qb::uuid decoded;
    uuids::from_json(encoded, decoded);
    EXPECT_EQ(decoded, id);
}

// =============================================================================
// TYPED put<T> OVERLOADS (CharPipe, lifted from test-file-operations.cpp)
// =============================================================================

/**
 * @test The typed `put<T>` overloads each append their value, and a pipe streams to an ostream.
 * @brief Lifted verbatim-in-intent from test-file-operations.cpp::CharPipeTypedPutAndStreamOutput
 *        (it exercised `pipe`, not the filesystem). Covers `put<char>`, `put<unsigned char>`,
 *        `put<const char*>` (incl. the empty-string no-op), `put<std::string>`,
 *        `put<std::string_view>`, `put<pipe<char>>` (pipe-into-pipe), the zero-length `put`/`write`
 *        no-ops, and `operator<<` to a std::ostream.
 */
TEST(JsonPipe, TypedPutOverloadsAppendAndStream) {
    qb::allocator::pipe<char> source;
    source.put<char>('q');
    source.put<unsigned char>(static_cast<unsigned char>('b'));
    source.put<const char *>(""); // empty C-string is a no-op
    source.put<std::string>(std::string("-"));
    source.put<std::string_view>(std::string_view("io"));
    EXPECT_EQ(source.view(), "qb-io");

    qb::allocator::pipe<char> copied;
    copied.put<qb::allocator::pipe<char>>(source); // pipe-into-pipe
    copied.put("", 0);                             // zero-length put is a no-op
    copied.write("", 0);                           // zero-length write is a no-op
    EXPECT_EQ(copied.str(), "qb-io");

    std::ostringstream out;
    out << copied;
    EXPECT_EQ(out.str(), "qb-io");
}

// =============================================================================
// BINARY VALUES (Huly QB-326)
// =============================================================================

/**
 * @test A binary value serializes as dump() writes it, wherever it sits
 * @brief The serializer's switch had no case for `value_t::binary` and wrote NOTHING for one: `{"a":}` for a member,
 *        `[]` for an array holding one. A binary value is written the way nlohmann's own dump() writes it,
 *        `{"bytes":[...],"subtype":...}`, at the top level, as an object member and as an array element.
 */
TEST(JsonPipe, SerializesBinaryValuesAsDumpDoes) {
    const qb::json values[] = {
        qb::json::binary(std::vector<std::uint8_t>{}), qb::json::binary(std::vector<std::uint8_t>{0x00, 0x7f, 0xff}),
        qb::json::binary(std::vector<std::uint8_t>{0x01, 0x02}, 42)
    };
    for (const qb::json &bin : values) {
        EXPECT_EQ(pipe_json(bin), bin.dump());

        const qb::json member = {{"a", bin}};
        EXPECT_EQ(pipe_json(member), member.dump());
        EXPECT_FALSE(qb::json::parse(pipe_json(member), nullptr, false).is_discarded()) << "the member is valid JSON";

        const qb::json element = qb::json::array({bin});
        EXPECT_EQ(pipe_json(element), element.dump());
    }
    EXPECT_EQ(pipe_json(values[1]), R"({"bytes":[0,127,255],"subtype":null})");
    EXPECT_EQ(pipe_json(values[2]), R"({"bytes":[1,2],"subtype":42})");
}

// =============================================================================
// THE WHOLE VALUE OR NOTHING (Huly QB-1284)
// =============================================================================

/**
 * @test A value whose serialization throws part-way leaves the pipe as it found it, and the exception propagates.
 * @brief `put<json>` wrote piece by piece: a member's string that is no UTF-8 makes `dump()` throw (nlohmann's
 *        type_error 316) after `{"k":` -- or more, for a member after others, a nested one, an array's element --
 *        was written, and those octets stayed: a stream's peer read a frame cut in the middle, a datagram transport's
 *        record no longer described its queue. Each shape here is red with what was left
 *        when the rollback is removed.
 *        A KEY that is no UTF-8 throws the same, from `json(key).dump()`.
 */
TEST(JsonPipe, AValueWhosePutThrowsLeavesThePipeAsItFoundIt) {
    const std::string no_utf8("\xff");
    qb::json          member;
    member["k"] = no_utf8;
    qb::json after_others;
    after_others["a"] = 1;
    after_others["b"] = "two";
    after_others["c"] = no_utf8; // keys sorted: "a" and "b" are written first
    qb::json nested;
    nested["outer"]["inner"] = qb::json::array({1, no_utf8});
    qb::json key;
    key[no_utf8]         = 1;
    const qb::json array = qb::json::array({1, "two", no_utf8});
    struct shape {
        const char     *what;
        qb::json const &value;
    };
    for (const shape &throws :
         {shape{"a member", member}, shape{"a member after others", after_others}, shape{"a nested array's element", nested},
          shape{"a key", key}, shape{"an array's element", array}}) {
        SCOPED_TRACE(throws.what);
        qb::allocator::pipe<char> pipe;
        pipe << "x";
        EXPECT_THROW(pipe.put<qb::json>(throws.value), qb::json::exception) << "the put did not throw: the shape proves nothing";
        EXPECT_EQ(pipe.str(), "x") << "the put that threw left what it had written";
        pipe << "y";
        EXPECT_EQ(pipe.str(), "xy") << "the pipe does not go on from where the put found it";
    }
    // A value that does not throw is put whole, as before.
    qb::allocator::pipe<char> pipe;
    pipe << "x";
    pipe.put<qb::json>(after_others.at("a"));
    EXPECT_EQ(pipe.str(), "x1");
}

/**
 * @test A put that MOVES the pipe before it throws -- compacts it to the front, then grows it -- leaves it as it found
 *       it (Huly QB-1284).
 * @brief The rollback takes back `size()` less the size before the put: it reads no address, so a put that
 *        reorders the live octets (`allocate_back()` with room at the front only) or moves them to a larger allocation
 *        before a later piece throws must still leave the octets the pipe held, in order, and nothing more. The pipe
 *        holds 100 octets at 2 900 of its 4 096 (the rest retired, `free_front()`); the value writes three members of
 *        1 500 octets -- the first one does not fit behind them: the pipe is COMPACTED to its front; the third does not
 *        fit in the 4 096: the pipe GROWS -- and then the fourth member's string, which is no UTF-8, throws. Each move
 *        is asserted, not assumed.
 */
TEST(JsonPipe, AValueWhosePutMovesThePipeBeforeItThrowsLeavesThePipeAsItFoundIt) {
    qb::allocator::pipe<char> pipe;
    const std::size_t         capacity = pipe.capacity();
    ASSERT_GE(capacity, 4096u) << "the pipe's first allocation is not the one this case is written for";
    const std::string held(100, 'h');
    pipe << std::string(2900, 'r') << held;
    pipe.free_front(2900); // retired: the room is at the front
    ASSERT_EQ(pipe.str(), held);
    ASSERT_EQ(pipe.begin() - pipe.data(), 2900) << "the octets held do not lie where the case needs them";
    qb::json value;
    value["a"] = std::string(1500, 'a'); // keys sorted: "a", "b", "c", then "d"
    value["b"] = std::string(1500, 'b');
    value["c"] = std::string(1500, 'c');
    value["d"] = std::string("\xff");
    EXPECT_THROW(pipe.put<qb::json>(value), qb::json::exception) << "the put did not throw: the case proves nothing";
    EXPECT_EQ(pipe.begin(), pipe.data()) << "the put did not compact the pipe: the case proves nothing";
    EXPECT_GT(pipe.capacity(), capacity) << "the put did not grow the pipe: the case proves nothing";
    EXPECT_EQ(pipe.str(), held) << "the put that moved the pipe and threw left what it had written, or lost what it held";
    pipe << "y";
    EXPECT_EQ(pipe.str(), held + "y") << "the pipe does not go on from where the put found it";
}

// =============================================================================
// pipe.h's free operator<< and a json: no conversion reaches it (Huly QB-1284)
// =============================================================================

namespace {

/// A class whose `operator<<` is a member of its BASE -- an application's sink, a session that forwards to its
/// stream: an object of the derived class reaches it through a derived-to-base conversion.
struct appends_to_a_pipe {
    qb::allocator::pipe<char> out;
    template <typename T>
    appends_to_a_pipe &
    operator<<(T const &value) {
        out << value;
        return *this;
    }
};
struct derived_appender : appends_to_a_pipe {};

} // namespace

/**
 * @test A json -- a name, a const name, a temporary -- streamed into a class whose `operator<<` is its base's member
 *       reaches that member, and streamed into a `std::ostream` reaches nlohmann's own operator.
 * @brief pipe.h's free operator takes a pipe, or what converts to one. MSVC took a json for convertible to a pipe, and
 *        read the six as ambiguous in 3.3.0 (C2666: the free operator the better for the stream, the other one for
 *        the json); g++ and clang see no such conversion. The from_json pipe.h deletes says so to every compiler.
 */
TEST(JsonPipe, AJsonStreamedIntoAClassThroughItsBasesOperatorReachesThatOperator) {
    qb::json         value = {{"k", 1}};
    derived_appender by_name, by_const_name, as_a_temporary;
    by_name << value;
    by_const_name << std::as_const(value);
    as_a_temporary << qb::json{{"k", 1}};
    EXPECT_EQ(by_name.out.str(), R"({"k":1})");
    EXPECT_EQ(by_const_name.out.str(), R"({"k":1})");
    EXPECT_EQ(as_a_temporary.out.str(), R"({"k":1})");

    std::ostringstream printed, printed_const, printed_temporary;
    printed << value;
    printed_const << std::as_const(value);
    printed_temporary << qb::json{{"k", 1}};
    EXPECT_EQ(printed.str(), R"({"k":1})");
    EXPECT_EQ(printed_const.str(), R"({"k":1})");
    EXPECT_EQ(printed_temporary.str(), R"({"k":1})");
}

// =============================================================================
// pipe.h's free operator<<: what it takes for a pipe, and what it leaves to a program (Huly QB-1284)
// =============================================================================

// In the GLOBAL namespace, as a program's own declarations: pipe.h's operator stands there too, and is a candidate for
// each `stream << operand` written below while the class it meets is declared and not yet defined.
struct json_pipe_declared_operand;
std::ostream &operator<<(std::ostream &, json_pipe_declared_operand const &);
inline std::ostream &
json_pipe_send(std::ostream &os, json_pipe_declared_operand const &operand) {
    return os << operand; // the program's own operator: nothing is asked of a class that is incomplete
}

struct json_pipe_declared_stream;
json_pipe_declared_stream &operator<<(json_pipe_declared_stream &, std::string_view);
inline json_pipe_declared_stream &
json_pipe_send(json_pipe_declared_stream &stream, qb::allocator::pipe<char> const &pipe) {
    return stream << pipe; // pipe.h's operator -- a pipe converts to no string_view --, into a class incomplete here
}

struct json_pipe_declared_operand {
    int value = 0;
};
std::ostream &
operator<<(std::ostream &os, json_pipe_declared_operand const &operand) {
    return os << "operand:" << operand.value;
}

struct json_pipe_declared_stream {
    std::string got;
};
json_pipe_declared_stream &
operator<<(json_pipe_declared_stream &stream, std::string_view octets) {
    stream.got += octets;
    return stream;
}

/// A class this unit never defines.
struct json_pipe_never_defined;

/// A program with operators of its own for its classes: what it prints says which operator answered.
namespace json_pipe_program {

/// A class derived from the pipe that the program prints itself, and a class derived from that one.
struct framed : qb::allocator::pipe<char> {};
inline std::ostream &
operator<<(std::ostream &os, framed const &) {
    return os << "the program's";
}
struct more : framed {};

/// A class the program prints itself, and one derived from it that also converts to a pipe it holds.
struct named {};
inline std::ostream &
operator<<(std::ostream &os, named const &) {
    return os << "the program's";
}
struct holder : named {
    operator qb::allocator::pipe<char> const &() const {
        return held;
    }
    qb::allocator::pipe<char> held;
};

/// ... and one derived from it whose conversion BUILDS a pipe.
struct builder : named {
    operator qb::allocator::pipe<char>() const {
        qb::allocator::pipe<char> built;
        built << "octets";
        return built;
    }
};

} // namespace json_pipe_program

/// A program with a stream of its own and a generic operator for it, found through the stream: it says "generic" for
/// an operand it is given, and "pipe.h" for the string_view pipe.h's operator sends it.
namespace json_pipe_generic {

struct sink {
    std::string said;
};
template <typename S, typename T>
S &
operator<<(S &stream, T const &) {
    stream.said += std::is_same_v<T, std::string_view> ? "pipe.h" : "generic";
    return stream;
}

} // namespace json_pipe_generic

// A named namespace: the datagram object is handed to framework templates (qb/scripts/check-coro-fixture-linkage.py).
namespace json_pipe_test {

using pipe = qb::allocator::pipe<char>;

/// A class of an application's built on the pipe.
struct framed : pipe {};

/// A class that holds a pipe and converts to it, one whose conversion function is not const, and one whose
/// conversion BUILDS a pipe.
struct holds_a_pipe {
    operator pipe const &() const {
        return held;
    }
    pipe held;
};
struct lends_its_pipe {
    operator pipe &() {
        return held;
    }
    pipe held;
};
struct builds_a_pipe {
    operator pipe() const {
        pipe built;
        built << "built";
        return built;
    }
};

/// Classes whose conversion is asked of the operand as it is written: one that is not const, one of a temporary alone,
/// one that builds a CONST pipe, and a union.
struct builds_when_not_const {
    operator pipe() {
        pipe built;
        built << "not const";
        return built;
    }
};
struct builds_of_a_temporary {
    operator pipe() && {
        pipe built;
        built << "temporary";
        return built;
    }
};
struct builds_a_const_pipe {
    operator pipe const() const {
        pipe built;
        built << "const";
        return built;
    }
};
union builds_as_a_union {
    int unused;
        operator pipe() const {
        pipe built;
        built << "union";
        return built;
    }
};

/// A class that converts to ANYTHING it is asked for, by a conversion function that is a template with no constraint
/// and fills what it is asked for.
struct converts_to_anything {
    template <typename Asked>
    operator Asked() const {
        Asked asked;
        asked << "anything";
        return asked;
    }
};

/// The same, making what it is asked for of nothing: the pipe it converts to is empty.
struct converts_to_anything_empty {
    template <typename Asked>
    operator Asked() const {
        return Asked{};
    }
};

/// What a conversion function that is a template was asked for: "const pipe", or what else it was.
template <typename Asked>
std::string
name_of_what_is_asked() {
    return std::string(std::is_const_v<Asked> ? "const " : "") + (std::is_volatile_v<Asked> ? "volatile " : "")
           + (std::is_same_v<std::remove_cv_t<Asked>, pipe> ? "pipe" : "something else");
}

/// Classes that hold a pipe and lend a REFERENCE to anything they are asked for: with no constraint, by a reference, a
/// reference to const and an rvalue reference; and constrained to what is not volatile, to the pipe named through a
/// reference to const, and to the pipe, const or not.
struct lends_what_it_holds {
    lends_what_it_holds() {
        held << "lent";
    }
    mutable pipe        held;
    mutable std::string asked;
};
struct lends_anything : lends_what_it_holds {
    template <typename Asked>
    operator Asked &() const {
        asked = name_of_what_is_asked<Asked>();
        return held;
    }
};
struct lends_anything_const : lends_what_it_holds {
    template <typename Asked>
    operator Asked const &() const {
        asked = name_of_what_is_asked<Asked const>();
        return held;
    }
};
struct lends_anything_to_move : lends_what_it_holds {
    template <typename Asked>
    operator Asked &&() const {
        asked = name_of_what_is_asked<Asked>();
        return static_cast<Asked &&>(held);
    }
};
struct lends_what_is_not_volatile : lends_what_it_holds {
    template <typename Asked>
    requires(!std::is_volatile_v<Asked>)
    operator Asked &() const {
        asked = name_of_what_is_asked<Asked>();
        return held;
    }
};
struct lends_a_const_pipe_alone : lends_what_it_holds {
    template <typename Asked>
    requires std::same_as<Asked, pipe>
    operator Asked const &() const {
        asked = name_of_what_is_asked<Asked const>();
        return held;
    }
};
struct lends_a_pipe_const_or_not : lends_what_it_holds {
    template <typename Asked>
    requires std::same_as<std::remove_const_t<Asked>, pipe>
    operator Asked &() const {
        asked = name_of_what_is_asked<Asked>();
        return held;
    }
};

/// A stream of a program's that takes a std::string_view and nothing that converts to one.
struct takes_a_string_view_alone {
    std::string got;
    template <std::same_as<std::string_view> View>
    takes_a_string_view_alone &
    operator<<(View octets) {
        got += octets;
        return *this;
    }
};

/// A stream of a program's whose operator<< is its own member: called by its name, `operator<<(stream, x)`, only
/// pipe.h's operator is found.
struct stream_with_a_member {
    std::string got;
    stream_with_a_member &
    operator<<(std::string_view octets) {
        got += octets;
        return *this;
    }
};

/// A stream of a program's that has no operator of its own: what is sent into it is sent by pipe.h, or not at all.
struct outlet {
    std::string got;
};

/// A datagram object, never started: what its `<<` returns is the datagram as it is built. `publish_a_json` and the
/// session's below are compiled and never called: that they compile is their case -- the eight are C2666 in 3.3.0 with
/// MSVC. What a json sent this way over TCP reads as at the other end is `qb-io-test-system-session-json`'s case.
class datagram_object : public qb::io::use<datagram_object>::udp::server {
public:
    using Protocol = qb::protocol::text::command<datagram_object>;
    void
    on(Protocol::message &&) {}
    void
    publish_a_json(qb::json &value) {
        *this << value;
        *this << std::as_const(value);
        *this << qb::json{{"k", 1}};
        *this << "a" << value;
    }
};
class stream_object : public qb::io::use<stream_object>::tcp::client<> {
public:
    using Protocol = qb::protocol::text::command<stream_object>;
    void
    on(Protocol::message &&) {}
    void
    publish_a_json(qb::json &value) {
        *this << value;
        *this << std::as_const(value);
        *this << qb::json{{"k", 1}};
        *this << "a" << value;
    }
};
using datagram = std::remove_cvref_t<decltype(std::declval<datagram_object &>() << 1)>;

/// Whether the `operator<<` of the global namespace -- pipe.h's, named by its scope: no member `operator<<` of the
/// stream is a candidate, and no operator of another namespace -- takes `Operand` sent into `Stream`. `Operand` says
/// how it is sent: `T &` a name, `T const &` a const name, `T` a temporary.
template <typename Stream, typename Operand>
concept sent_by_pipe_h = requires(Stream &stream) { ::operator<<(stream, std::declval<Operand>()); };

// a pipe, by a name, a const name, as a temporary
static_assert(sent_by_pipe_h<outlet, pipe &>);
static_assert(sent_by_pipe_h<outlet, pipe const &>);
static_assert(sent_by_pipe_h<outlet, pipe>);
// a class derived from it, the same three
static_assert(sent_by_pipe_h<outlet, framed &>);
static_assert(sent_by_pipe_h<outlet, framed const &>);
static_assert(sent_by_pipe_h<outlet, framed>);
// a class whose own conversion yields a pipe it holds; a conversion function that is not const, on what is not const
static_assert(sent_by_pipe_h<outlet, std::reference_wrapper<pipe>>);
static_assert(sent_by_pipe_h<outlet, std::reference_wrapper<const pipe>>);
static_assert(sent_by_pipe_h<outlet, holds_a_pipe &>);
static_assert(sent_by_pipe_h<outlet, holds_a_pipe const &>);
static_assert(sent_by_pipe_h<outlet, holds_a_pipe>);
static_assert(sent_by_pipe_h<outlet, lends_its_pipe &>);
static_assert(!sent_by_pipe_h<outlet, lends_its_pipe const &>);
// a class whose conversion BUILDS a pipe, by a name, a const name, as a temporary
static_assert(sent_by_pipe_h<outlet, builds_a_pipe &>);
static_assert(sent_by_pipe_h<outlet, builds_a_pipe const &>);
static_assert(sent_by_pipe_h<outlet, builds_a_pipe>);
// each as it is written: a conversion that is not const is asked of what is not const, one of a temporary of a
// temporary, and a union is asked as a class is
static_assert(sent_by_pipe_h<outlet, builds_when_not_const &>);
static_assert(sent_by_pipe_h<outlet, builds_when_not_const>);
static_assert(!sent_by_pipe_h<outlet, builds_when_not_const const &>);
static_assert(sent_by_pipe_h<outlet, builds_of_a_temporary>);
static_assert(!sent_by_pipe_h<outlet, builds_of_a_temporary &>);
static_assert(sent_by_pipe_h<outlet, builds_as_a_union &>);
static_assert(sent_by_pipe_h<outlet, builds_as_a_union const &>);
// a pipe built const: the operand is a reference to const, as 3.3.0's was
static_assert(sent_by_pipe_h<outlet, builds_a_const_pipe &>);
static_assert(sent_by_pipe_h<outlet, builds_a_const_pipe const &>);
static_assert(sent_by_pipe_h<outlet, builds_a_const_pipe>);
// and it is a reference, never a pipe of the operator's own: what is sent is not copied first
template <typename Operand>
using sends_into_outlet = outlet &(*) (outlet &, Operand);
template <typename Operand>
concept operand_of_pipe_h_is = requires(sends_into_outlet<Operand> sends) { sends = ::operator<< <outlet>; };
static_assert(operand_of_pipe_h_is<pipe const &> && !operand_of_pipe_h_is<pipe>);
// an empty braced list, the operator called by its name: an empty pipe, as the parameter of 3.3.0 made one
static_assert(requires(outlet &stream) { ::operator<<(stream, {}); });
// a class that converts to anything is asked for a pipe, by a name, a const name and as a temporary: nothing of qb's
// stands between the class and the pipe
static_assert(sent_by_pipe_h<outlet, converts_to_anything &>);
static_assert(sent_by_pipe_h<outlet, converts_to_anything const &>);
static_assert(sent_by_pipe_h<outlet, converts_to_anything>);
static_assert(sent_by_pipe_h<outlet, converts_to_anything_empty const &>);
// a class that lends a reference to what it is asked for, constrained or not
static_assert(sent_by_pipe_h<outlet, lends_anything const &>);
static_assert(sent_by_pipe_h<outlet, lends_anything_const const &>);
static_assert(sent_by_pipe_h<outlet, lends_anything_to_move const &>);
static_assert(sent_by_pipe_h<outlet, lends_what_is_not_volatile const &>);
static_assert(sent_by_pipe_h<outlet, lends_a_const_pipe_alone const &>);
static_assert(sent_by_pipe_h<outlet, lends_a_pipe_const_or_not const &>);
// a qb::json is no pipe, and converts to none (MSVC took it for convertible in 3.3.0); a class that is not defined is no
// pipe either: it is asked nothing
static_assert(!sent_by_pipe_h<outlet, qb::json const &>);
static_assert(!sent_by_pipe_h<outlet, qb::json &>);
static_assert(!sent_by_pipe_h<outlet, qb::json>);
static_assert(!std::is_convertible_v<qb::json, pipe>);
static_assert(!std::is_convertible_v<qb::json &, pipe>);
static_assert(!std::is_convertible_v<qb::json const &, pipe>);
static_assert(!sent_by_pipe_h<outlet, json_pipe_never_defined &>);
// nor a pipe of another item: the operator sends octets
static_assert(!sent_by_pipe_h<outlet, qb::allocator::pipe<int> &>);
static_assert(!sent_by_pipe_h<outlet, qb::allocator::pipe<int> const &>);
// a stream whose class is not defined is asked nothing of its bases either: it is no async io object
static_assert(sent_by_pipe_h<json_pipe_never_defined, pipe const &>);
// never into a pipe nor an async io object: each has an operator<< of its own
static_assert(!sent_by_pipe_h<pipe, pipe const &>);
static_assert(!sent_by_pipe_h<pipe, framed const &>);
static_assert(!sent_by_pipe_h<pipe, std::reference_wrapper<pipe>>);
static_assert(!sent_by_pipe_h<pipe, builds_a_pipe const &>);
static_assert(!sent_by_pipe_h<datagram_object, pipe const &>);
static_assert(!sent_by_pipe_h<datagram_object, framed const &>);
static_assert(!sent_by_pipe_h<datagram_object, std::reference_wrapper<pipe>>);
static_assert(!sent_by_pipe_h<datagram_object, builds_a_pipe const &>);
// nor into the datagram a datagram object builds, whose own operator<< appends a pipe to it: by a name, a const name
// and as a temporary (what is sent is read in `qb-io-test-system-datagram-own-errors`)
static_assert(!sent_by_pipe_h<datagram, pipe const &>);
static_assert(!sent_by_pipe_h<datagram, framed const &>);
static_assert(!sent_by_pipe_h<datagram, std::reference_wrapper<pipe>>);
static_assert(!sent_by_pipe_h<const datagram, holds_a_pipe const &>);
static_assert(!sent_by_pipe_h<datagram, builds_a_pipe const &>);
static_assert(std::is_same_v<decltype(std::declval<datagram &>() << std::declval<pipe &>()), datagram &>);
static_assert(std::is_same_v<decltype(std::declval<datagram &>() << std::declval<pipe const &>()), datagram &>);
static_assert(std::is_same_v<decltype(std::declval<datagram &>() << std::declval<pipe>()), datagram &>);
static_assert(!noexcept(std::declval<datagram &>() << std::declval<pipe const &>()));

} // namespace json_pipe_test

/// Where the expression is written beside a program's operator for any stream, a const pipe is given to the program's:
/// the datagram's own stands in a base of its builder, as the object's does, and one reading is left. The program's alone
/// is `noexcept`.
namespace json_pipe_generic_beside_a_datagram {

template <typename S, typename T>
S &operator<<(S &, T const &) noexcept;

using json_pipe_test::datagram;
using json_pipe_test::pipe;
static_assert(std::is_same_v<decltype(std::declval<datagram &>() << std::declval<pipe const &>()), datagram &>);
static_assert(noexcept(std::declval<datagram &>() << std::declval<pipe const &>()));

} // namespace json_pipe_generic_beside_a_datagram

/**
 * @test A class derived from the pipe is sent into a stream as the pipe is: its octets.
 * @brief pipe.h's `operator<<(stream &, pipe<char> const &)` takes a class derived from the pipe by the conversion to
 *        its base, as in 3.3.0: by a name, by a const name, handed over with `std::move`, and as a temporary -- a
 *        reference to const binds to each.
 */
TEST(JsonPipe, AClassDerivedFromThePipeIsSentIntoAStreamAsItsOctets) {
    json_pipe_test::framed derived;
    derived << "abc" << 7;
    json_pipe_test::framed moved;
    moved << "moved";
    const auto made = [] {
        json_pipe_test::framed temporary;
        temporary << "made";
        return temporary;
    };

    std::ostringstream by_name, by_const_name, handed_over, as_a_temporary;
    by_name << derived;
    by_const_name << std::as_const(derived);
    handed_over << std::move(moved);
    as_a_temporary << made();
    EXPECT_EQ(by_name.str(), "abc7");
    EXPECT_EQ(by_const_name.str(), "abc7");
    EXPECT_EQ(handed_over.str(), "moved");
    EXPECT_EQ(as_a_temporary.str(), "made");

    by_name << '/' << derived << '/'; // in a chain: the stream is returned
    EXPECT_EQ(by_name.str(), "abc7/abc7/");
}

/**
 * @test What converts to a pipe it holds is sent into a stream as that pipe: `std::ref`, `std::cref`, a class's own
 *       conversion, const or not.
 * @brief The operator's operand is a `pipe<char> const &` that is not deduced, as in 3.3.0, so a conversion function
 *        reaches it.
 */
TEST(JsonPipe, WhatConvertsToAPipeItHoldsIsSentIntoAStreamAsItsOctets) {
    qb::allocator::pipe<char> pipe;
    pipe << "abc" << 7;
    json_pipe_test::holds_a_pipe holder;
    holder.held << "held";
    json_pipe_test::lends_its_pipe lender;
    lender.held << "lent";

    std::ostringstream by_ref, by_cref, by_conversion, by_const_conversion, by_temporary, by_a_conversion_not_const;
    by_ref << std::ref(pipe);
    by_cref << std::cref(pipe);
    by_conversion << holder;
    by_const_conversion << std::as_const(holder);
    by_temporary << json_pipe_test::holds_a_pipe{};
    by_a_conversion_not_const << lender;
    EXPECT_EQ(by_ref.str(), "abc7");
    EXPECT_EQ(by_cref.str(), "abc7");
    EXPECT_EQ(by_conversion.str(), "held");
    EXPECT_EQ(by_const_conversion.str(), "held");
    EXPECT_EQ(by_temporary.str(), "");
    EXPECT_EQ(by_a_conversion_not_const.str(), "lent");

    by_ref << '/' << std::ref(pipe) << '/' << holder; // in a chain: the stream is returned
    EXPECT_EQ(by_ref.str(), "abc7/abc7/held");
}

/**
 * @test A class whose conversion BUILDS a pipe -- `operator pipe<char>() const` -- is sent into a stream as the pipe it
 *       builds, as in 3.3.0: by a name, by a const name, as a temporary.
 * @brief The operator's `pipe<char> const &` binds to the pipe such a class builds: the conversion 3.3.0 asked, so
 *        the class is asked as the operand is written -- a name, a const name, a temporary -- and a conversion function
 *        that is not const, that a temporary alone has, or that builds a const pipe, answers as it did in 3.3.0; so does
 *        a union's.
 */
TEST(JsonPipe, AClassThatBuildsAPipeIsSentIntoAStreamAsThePipeItBuilds) {
    json_pipe_test::builds_a_pipe built;

    std::ostringstream by_name, by_const_name, as_a_temporary;
    by_name << built;
    by_const_name << std::as_const(built);
    as_a_temporary << json_pipe_test::builds_a_pipe{};
    EXPECT_EQ(by_name.str(), "built");
    EXPECT_EQ(by_const_name.str(), "built");
    EXPECT_EQ(as_a_temporary.str(), "built");

    by_name << '/' << built << '/'; // in a chain: the stream is returned
    EXPECT_EQ(by_name.str(), "built/built/");

    // The operand is asked as it is written: a conversion that is not const, one of a temporary alone, a union's, and
    // one that builds a const pipe.
    json_pipe_test::builds_when_not_const not_const;
    json_pipe_test::builds_as_a_union     a_union{};
    std::ostringstream                    built_not_const, built_not_const_temporary, built_of_a_temporary, built_by_a_union, built_const;
    built_not_const << not_const;
    built_not_const_temporary << json_pipe_test::builds_when_not_const{};
    built_of_a_temporary << json_pipe_test::builds_of_a_temporary{};
    built_by_a_union << a_union;
    built_const << json_pipe_test::builds_a_const_pipe{};
    EXPECT_EQ(built_not_const.str(), "not const");
    EXPECT_EQ(built_not_const_temporary.str(), "not const");
    EXPECT_EQ(built_of_a_temporary.str(), "temporary");
    EXPECT_EQ(built_by_a_union.str(), "union");
    EXPECT_EQ(built_const.str(), "const");

    // An empty braced list, the operator called by its name: an empty pipe is sent, and the stream returned.
    json_pipe_test::stream_with_a_member stream;
    operator<<(operator<<(stream, {}), built);
    EXPECT_EQ(stream.got, "built");
}

/**
 * @test A class that converts to anything it is asked for -- a conversion function that is a template with no
 *       constraint -- is asked for a `pipe<char>` and sent as that pipe, as in 3.3.0: by a name, as a temporary, and by
 *       a const name.
 * @brief The operand is the pipe itself: nothing of qb's stands between the class and the pipe. A class of qb's there,
 *        with a constructor for what converts to a pipe, would be reached by a const object both ways -- the object's
 *        own function, that constructor --, and neither is the better one.
 */
TEST(JsonPipe, AClassThatConvertsToAnythingIsAskedForAPipe) {
    json_pipe_test::converts_to_anything      anything;
    json_pipe_test::takes_a_string_view_alone by_name, by_const_name, as_a_temporary, an_empty_one;
    by_name << anything;
    by_const_name << std::as_const(anything);
    as_a_temporary << json_pipe_test::converts_to_anything{};
    EXPECT_EQ(by_name.got, "anything");
    EXPECT_EQ(by_const_name.got, "anything");
    EXPECT_EQ(as_a_temporary.got, "anything");

    const json_pipe_test::converts_to_anything_empty nothing{};
    an_empty_one << nothing;
    EXPECT_EQ(an_empty_one.got, "");
}

/// `Lender` sent by a name, by a const name and as a temporary: what each stream got, and what a sent name was asked for --
/// what the parameter of 3.3.0's operator asks it for with the same compiler: a const pipe, but for a conversion to an
/// rvalue reference with Visual Studio 2022's, which asks for a pipe and moves the one it is lent (Huly QB-1360).
template <typename Lender>
void
lends_as_in_3_3_0(char const *which) {
    Lender const in_3_3_0{};
    [](json_pipe_test::pipe const &) {
    }(in_3_3_0);
    Lender                                    lender;
    Lender const                              const_lender{};
    json_pipe_test::takes_a_string_view_alone by_name, by_const_name, as_a_temporary;
    by_name << lender;
    EXPECT_EQ(lender.asked, in_3_3_0.asked) << which;
    by_const_name << const_lender;
    EXPECT_EQ(const_lender.asked, in_3_3_0.asked) << which;
    as_a_temporary << Lender{};
    EXPECT_EQ(by_name.got, "lent") << which;
    EXPECT_EQ(by_const_name.got, "lent") << which;
    EXPECT_EQ(as_a_temporary.got, "lent") << which;
}

/**
 * @test A class whose conversion function is a template that yields a REFERENCE is asked for a `pipe<char> const`, and
 *       sent as the pipe it lends, as in 3.3.0: with no constraint, or constrained to what is not volatile or to the pipe.
 * @brief A template conversion function sees the type of the operator's parameter: that type is what 3.3.0's was, a
 *        `pipe<char> const &`. One more qualifier there is one the class is asked for, and may refuse.
 */
TEST(JsonPipe, AClassThatLendsAReferenceToWhatItIsAskedForIsAskedForAConstPipe) {
    lends_as_in_3_3_0<json_pipe_test::lends_anything>("a reference to anything");
    lends_as_in_3_3_0<json_pipe_test::lends_anything_const>("a reference to const anything");
    lends_as_in_3_3_0<json_pipe_test::lends_anything_to_move>("an rvalue reference to anything");
    lends_as_in_3_3_0<json_pipe_test::lends_what_is_not_volatile>("a reference to what is not volatile");
    lends_as_in_3_3_0<json_pipe_test::lends_a_const_pipe_alone>("a reference to const, of the pipe alone");
    lends_as_in_3_3_0<json_pipe_test::lends_a_pipe_const_or_not>("a reference to the pipe, const or not");
}

/**
 * @test A program's own operator for its class, or for a base of it, answers where 3.3.0 let it: for a class derived
 *       from a class derived from the pipe, and for a class that also converts to a pipe.
 * @brief The operator of 3.3.0 took a `pipe<char> const &`: a class derived from the pipe reached it by a
 *        derived-to-base conversion, a class that converts by its conversion function, and the program's operator for
 *        a nearer base was the better match. An operand DEDUCED as the class itself is an exact match for whatever it
 *        takes: it answered in the program's place, and printed the octets where the program printed its own text.
 */
TEST(JsonPipe, AProgramsOwnOperatorForABaseAnswersBeforePipeHs) {
    json_pipe_program::more derived;
    derived << "octets";
    json_pipe_program::holder holder;
    holder.held << "octets";
    json_pipe_program::builder builder;
    const auto                 made = [] {
        json_pipe_program::more temporary;
        temporary << "octets";
        return temporary;
    };

    // Into a std::ostream &, the stream the program's operators name: into a std::ostringstream the program's would
    // need a conversion for the stream and pipe.h's one for the operand, and the call is ambiguous, in 3.3.0 too.
    std::ostringstream by_name, as_a_temporary, converts, builds;
    std::ostream      &first = by_name, &second = as_a_temporary, &third = converts, &fourth = builds;
    first << derived;
    second << made();
    third << holder;
    fourth << builder;
    EXPECT_EQ(by_name.str(), "the program's") << "pipe.h's operator answered for a class whose base the program prints itself";
    EXPECT_EQ(as_a_temporary.str(), "the program's");
    EXPECT_EQ(converts.str(), "the program's") << "pipe.h's operator answered for a class whose base the program prints itself";
    EXPECT_EQ(builds.str(), "the program's") << "pipe.h's operator answered for a class whose base the program prints itself";
}

/**
 * @test Beside a program's generic `template <S, T> S &operator<<(S &, T const &)`, pipe.h's operator answers for a
 *       pipe and the program's for a class derived from the pipe and for a class that converts to one, by reference or
 *       by value, as in 3.3.0.
 * @brief For a pipe the two are exact matches and pipe.h's is the more specialized. For the two others the program's
 *        is the exact match, and pipe.h's a conversion away.
 */
TEST(JsonPipe, BesideAProgramsGenericOperatorPipeHsAnswersForAPipeAlone) {
    qb::allocator::pipe<char> pipe;
    pipe << "octets";
    json_pipe_test::framed derived;
    derived << "octets";
    json_pipe_test::holds_a_pipe holder;
    holder.held << "octets";

    json_pipe_test::builds_a_pipe built;

    json_pipe_generic::sink for_a_pipe, for_a_derived_class, for_a_holder, for_a_class_that_builds;
    for_a_pipe << pipe;
    for_a_derived_class << derived;
    for_a_holder << holder;
    for_a_class_that_builds << built;
    EXPECT_EQ(for_a_pipe.said, "pipe.h");
    EXPECT_EQ(for_a_derived_class.said, "generic");
    EXPECT_EQ(for_a_holder.said, "generic");
    EXPECT_EQ(for_a_class_that_builds.said, "generic");
}

/**
 * @test A program's `stream << operand` written where the operand's class, or the stream's, is declared and not
 *       defined compiles and reaches the operator the program meant.
 * @brief pipe.h's operator stands in the global namespace: it is a candidate for such an expression of a program's. It
 *        asks nothing of an incomplete operand, which converts to nothing, and reads a stream whose class is incomplete
 *        as no async io object. 3.3.0 compiled both.
 */
TEST(JsonPipe, AnOperandOrAStreamWhoseClassWasIncompleteReachesTheOperatorTheProgramMeant) {
    std::ostringstream os;
    json_pipe_send(os, json_pipe_declared_operand{7});
    EXPECT_EQ(os.str(), "operand:7");

    qb::allocator::pipe<char> pipe;
    pipe << "abc" << 7;
    json_pipe_declared_stream stream;
    json_pipe_send(stream, pipe);
    EXPECT_EQ(stream.got, "abc7");
}

// =============================================================================
// `value_type`: the name only the pipe's private base declares (Huly QB-1284)
// =============================================================================

/// Programs of 3.3.0 that write `typename <a pipe>::value_type`. The pipe has the name from its private base alone,
/// std::allocator: g++ and clang refuse it, and MSVC's own compiler, which checks no access there, compiled each of them.
/// Each is a template, so that a compiler that refuses the name refuses the program and not this unit.
namespace json_pipe_names {

using qb::allocator::pipe;

/// Whether the compiler lets a program write `typename T::value_type`.
template <typename T>
concept names_its_value_type = requires { typename T::value_type; };

/// The shape of 3.3.0's pipe with nothing of qb's: what the compiler answers for it is what 3.3.0's pipe answered.
template <typename T>
class buffer_of_3_3_0 : std::allocator<T> {};
template <typename T>
class pipe_of_3_3_0 : public buffer_of_3_3_0<T> {};

static_assert(names_its_value_type<pipe<char>> == names_its_value_type<pipe_of_3_3_0<char>>);
static_assert(names_its_value_type<pipe<int>> == names_its_value_type<pipe_of_3_3_0<int>>);

// pipe.h speaks for the pipe of characters alone, the one its operator takes: of a json and another pipe the compiler
// answers what it did in 3.3.0
static_assert(std::is_convertible_v<qb::json, pipe<int>> == names_its_value_type<pipe_of_3_3_0<int>>);

/// The name written outside any class, of the pipe of `Item`.
template <typename Item>
Item
written_outside(pipe<Item> const &sent) {
    typename pipe<Item>::value_type first = *sent.begin();
    return first;
}

/// In a function template a pipe is given to, and as the default of a template parameter.
template <typename Container>
char
in_a_body(Container const &sent) {
    typename Container::value_type first = *sent.begin();
    return first;
}
template <typename Container, typename Value = typename Container::value_type>
Value
by_default(Container const &sent) {
    return *sent.begin();
}

/// In a class template that reads it, and in a class template derived from the pipe.
template <typename Container>
struct reads_it {
    using type = typename Container::value_type;
};
template <typename Item>
struct derived_from_the_pipe : pipe<Item> {
    typename pipe<Item>::value_type mark{};
};

/// The programs, run where the compiler takes the name. Every type depends on the two items: where it does not take it,
/// nothing of them is instantiated.
template <typename Item, typename Other>
std::string
run_the_programs(pipe<Item> &sent, pipe<Other> &others) {
    if constexpr (names_its_value_type<pipe<Item>> && names_its_value_type<pipe<Other>>) {
        struct derived : pipe<Item> {
            typename pipe<Item>::value_type mark{};
        };
        typename reads_it<pipe<Item>>::type   first = *sent.begin();
        derived                               local;
        derived_from_the_pipe<Item>           of_a_template;
        std::back_insert_iterator<pipe<Item>> into(sent); // it names the container's value_type in its members
        static_cast<void>(into);
        const bool answered = written_outside(sent) == 'o' && written_outside(others) == 7 && in_a_body(sent) == 'o' && by_default(sent) == 'o'
                              && first == 'o' && local.mark == 0 && of_a_template.mark == 0;
        return answered ? "accepted" : "accepted, and answered wrong";
    } else {
        return "not accepted, as in 3.3.0";
    }
}

} // namespace json_pipe_names

/**
 * @test A program of 3.3.0 that names a pipe's `value_type` is taken by the compilers that took it, and by those alone.
 * @brief MSVC read a json as convertible to a pipe through that name. Hiding the name in the pipe would answer for the
 *        json, and would refuse these programs there.
 */
TEST(JsonPipe, AProgramThatNamesTheValueTypeOfAPipeIsTakenWhereItWas) {
    qb::allocator::pipe<char> pipe;
    pipe << "octets";
    qb::allocator::pipe<int> numbers;
    numbers << 7;
    const bool taken_in_3_3_0 = json_pipe_names::names_its_value_type<json_pipe_names::pipe_of_3_3_0<char>>;
    EXPECT_EQ(json_pipe_names::run_the_programs(pipe, numbers), taken_in_3_3_0 ? "accepted" : "not accepted, as in 3.3.0");
}

/// A program with `from_json` functions of its own. None is in the pipe's namespace, where nlohmann finds one for a
/// pipe: those are the cases of json-pipe-own-from-json.cpp.
namespace json_pipe_reads {

/// A class derived from the pipe, and a class that holds one, each with its own from_json.
struct framed : qb::allocator::pipe<char> {};
inline void
from_json(qb::json const &from, framed &into) {
    into << from.get<std::string>();
}
struct holds {
    qb::allocator::pipe<char> held;
};
inline void
from_json(qb::json const &from, holds &into) {
    into.held << from.get<std::string>();
}

/// A class derived from the pipe that is a container: nlohmann's conversion to an array fills it.
struct container : qb::allocator::pipe<char> {
    using value_type = char;
    using iterator   = char *;
    iterator
    insert(iterator at, char octet) {
        const auto index  = at - begin(); // only ever the end here
        *allocate_back(1) = octet;
        return begin() + index;
    }
};

/// A value of the program's own, with a from_json for a pipe beside it.
struct value {
    std::string text;
};
inline void
from_json(value const &from, qb::allocator::pipe<char> &into) {
    into << from.text;
}

} // namespace json_pipe_reads

/// The same function called by its bare name on a json and a pipe the program has in hand.
namespace json_pipe_reads_by_name {

inline void
from_json(qb::json const &from, qb::allocator::pipe<char> &into) {
    into << from.get<std::string>();
}
inline std::string
read(qb::json const &from) {
    qb::allocator::pipe<char> into;
    from_json(from, into);
    return into.str();
}

} // namespace json_pipe_reads_by_name

/// A from_json that names neither of its operands, called by its bare name.
namespace json_pipe_reads_anything {

struct value {
    std::string text;
};
inline std::string
text_of(value const &from) {
    return from.text;
}
inline std::string
text_of(qb::json const &from) {
    return from.get<std::string>();
}
template <typename From, typename Into>
void
from_json(From const &from, Into &into) {
    into << text_of(from);
}

/// Whether the call is taken.
template <typename From>
concept read_into_a_pipe = requires(From const &from, qb::allocator::pipe<char> &into) { from_json(from, into); };

template <typename From>
std::string
read(From const &from) {
    if constexpr (read_into_a_pipe<From>) {
        qb::allocator::pipe<char> into;
        from_json(from, into);
        return into.str();
    } else {
        return "not accepted, as in 3.3.0";
    }
}

// a value of the program's own: with every compiler
static_assert(read_into_a_pipe<value>);
// a json: not with the compiler that reads a pipe's value_type, where nlohmann's own from_json for an array, found
// through the json, was as good a match in 3.3.0 (C2668)
static_assert(read_into_a_pipe<qb::json> != json_pipe_names::names_its_value_type<json_pipe_names::pipe_of_3_3_0<char>>);

} // namespace json_pipe_reads_anything

/**
 * @test A program's own `from_json` that fills a pipe, a class derived from one or a class that holds one is the one
 *       that is called, as in 3.3.0, beside the `from_json` pipe.h deletes.
 */
TEST(JsonPipe, AProgramsOwnFromJsonIsTheOneThatIsCalled) {
    const qb::json text = "octets";
    EXPECT_EQ(text.get<json_pipe_reads::framed>().str(), "octets");
    EXPECT_EQ(text.get<json_pipe_reads::holds>().held.str(), "octets");
    EXPECT_EQ(qb::json({111, 99, 116}).get<json_pipe_reads::container>().str(), "oct");

    qb::allocator::pipe<char> by_its_name;
    from_json(json_pipe_reads::value{"octets"}, by_its_name);
    EXPECT_EQ(by_its_name.str(), "octets");
    EXPECT_EQ(json_pipe_reads_by_name::read(text), "octets");

    EXPECT_EQ(json_pipe_reads_anything::read(json_pipe_reads_anything::value{"octets"}), "octets");
    EXPECT_EQ(json_pipe_reads_anything::read(text),
              json_pipe_reads_anything::read_into_a_pipe<qb::json> ? "octets" : "not accepted, as in 3.3.0");
}
