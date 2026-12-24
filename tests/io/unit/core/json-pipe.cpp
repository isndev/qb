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
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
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
 * @test A json streamed into a class whose `operator<<` is its base's member reaches that member.
 * @brief pipe.h's free `operator<<(stream &, Pipe const &)` takes its pipe as a DEDUCED parameter constrained to
 *        `pipe<char>`: no implicit conversion reaches it. With the parameter non-deduced -- `pipe<char>
 *        const &` --, MSVC takes the json for convertible to a pipe and reads `sink << value` as ambiguous
 *        (C2666: the free operator the better for the object, the base's member for the json); g++ and clang see no
 *        such conversion. The shape on an async object -- `object << j` -- no longer reaches the free operator
 *        (it excludes the async objects): this case is the deduced parameter's own
 *        witness, a build of MSVC's.
 */
TEST(JsonPipe, AJsonStreamedIntoAClassThroughItsBasesOperatorReachesThatOperator) {
    qb::json         value = {{"k", 1}};
    derived_appender sink;
    sink << value;
    EXPECT_EQ(sink.out.str(), R"({"k":1})");
}

// =============================================================================
// pipe.h's free operator<<: what it takes for a pipe, and what it leaves to a program (Huly QB-1284)
// =============================================================================

// In the GLOBAL namespace, as a program's own declarations: pipe.h's operators stand there too, and are candidates for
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
/// an operand it is given, and "pipe.h" for the string_view pipe.h's operators send it.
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
/// and a union.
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
/// pipe.h's operators are found.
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

/// A datagram object, never started: what its `<<` returns is the datagram as it is built.
class datagram_object : public qb::io::use<datagram_object>::udp::server {
public:
    using Protocol = qb::protocol::text::command<datagram_object>;
    void
    on(Protocol::message &&) {}
};
using datagram = std::remove_cvref_t<decltype(std::declval<datagram_object &>() << 1)>;

/// Whether an `operator<<` of the global namespace -- pipe.h's two, named by their scope: no member `operator<<` of
/// the stream is a candidate, and no operator of another namespace -- takes `Operand` sent into `Stream`. `Operand`
/// says how it is sent: `T &` a name, `T const &` a const name, `T` a temporary.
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
// an empty braced list, the operator called by its name: an empty pipe, as the parameter of 3.3.0 made one
static_assert(requires(outlet &stream) { ::operator<<(stream, {}); });
// a class that converts to anything is asked for a pipe, by a name and as a temporary -- and by a CONST name with
// every compiler but cl, whose operand is a class of pipe.h's (qb::allocator::detail::built_operand): a const object
// converts to that class by its own function as well as by the class's constructor, and cl finds no operator
static_assert(sent_by_pipe_h<outlet, converts_to_anything &>);
static_assert(sent_by_pipe_h<outlet, converts_to_anything>);
#if defined(_MSC_VER) && !defined(__clang__)
static_assert(!sent_by_pipe_h<outlet, converts_to_anything const &>);
#else
static_assert(sent_by_pipe_h<outlet, converts_to_anything const &>);
#endif
// a qb::json is no pipe, whatever MSVC takes it to convert to; nor is a class that is not defined: it is asked nothing
static_assert(!sent_by_pipe_h<outlet, qb::json const &>);
static_assert(!sent_by_pipe_h<outlet, qb::json &>);
static_assert(!sent_by_pipe_h<outlet, qb::json>);
static_assert(!sent_by_pipe_h<outlet, json_pipe_never_defined &>);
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
// the datagram a datagram object builds: a candidate for a pipe and for a class derived from it -- the datagram's own
// operator<< is the better match for each --, never for what converts
static_assert(sent_by_pipe_h<datagram, pipe const &>);
static_assert(!sent_by_pipe_h<datagram, std::reference_wrapper<pipe>>);
static_assert(!sent_by_pipe_h<const datagram, holds_a_pipe const &>);
static_assert(!sent_by_pipe_h<datagram, builds_a_pipe const &>);

} // namespace json_pipe_test

/**
 * @test A class derived from the pipe is sent into a stream as the pipe is: its octets.
 * @brief pipe.h's `operator<<(stream &, pipe<C> const &)` takes a class derived from `pipe<char>`, as the operator of
 *        3.3.0 did through its parameter `pipe<char> const &`: by a name, by a const name, handed over with
 *        `std::move`, and as a temporary -- a reference to const binds to each.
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
 * @brief 3.3.0 sent them through the conversion its parameter allowed. The second operator's operand is not deduced,
 *        so a conversion function reaches it: a `pipe<char> const volatile &`, a reference no temporary binds to -- a
 *        conversion that BUILDS a pipe is the third operator's.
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
 * @brief The third operator takes the pipe such a class builds, by a reference only a temporary binds to
 *        (`qb::allocator::detail::built_operand`): the conversion 3.3.0 asked, so the class is asked as the operand is
 *        written -- a name, a const name, a temporary -- and a conversion function that is not const, or that a
 *        temporary alone has, answers as it did in 3.3.0; so does a union's. cl takes a `qb::json` for convertible to
 *        a pipe by the same kind of conversion: there, and there only, the operand is a class of pipe.h's that a json
 *        does not convert to (the static_asserts above hold with cl too).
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

    // The operand is asked as it is written: a conversion that is not const, one of a temporary alone, a union's.
    json_pipe_test::builds_when_not_const not_const;
    json_pipe_test::builds_as_a_union     a_union{};
    std::ostringstream                    built_not_const, built_not_const_temporary, built_of_a_temporary, built_by_a_union;
    built_not_const << not_const;
    built_not_const_temporary << json_pipe_test::builds_when_not_const{};
    built_of_a_temporary << json_pipe_test::builds_of_a_temporary{};
    built_by_a_union << a_union;
    EXPECT_EQ(built_not_const.str(), "not const");
    EXPECT_EQ(built_not_const_temporary.str(), "not const");
    EXPECT_EQ(built_of_a_temporary.str(), "temporary");
    EXPECT_EQ(built_by_a_union.str(), "union");

    // An empty braced list, the operator called by its name: an empty pipe is sent, and the stream returned.
    json_pipe_test::stream_with_a_member stream;
    operator<<(operator<<(stream, {}), built);
    EXPECT_EQ(stream.got, "built");
}

/**
 * @test A class that converts to anything it is asked for -- a conversion function that is a template with no
 *       constraint -- is asked for a `pipe<char>` and sent as that pipe, as in 3.3.0: by a name, as a temporary, and by
 *       a const name.
 * @brief With the pipe itself as the operand nothing of qb's stands between the class and the pipe. With cl the operand
 *        is a class of pipe.h's: a const object converts to it by its own function as well as by that class's
 *        constructor, neither is the better one, and that one writing does not compile there (the static_assert above).
 */
TEST(JsonPipe, AClassThatConvertsToAnythingIsAskedForAPipe) {
    json_pipe_test::converts_to_anything      anything;
    json_pipe_test::takes_a_string_view_alone by_name, as_a_temporary;
    by_name << anything;
    as_a_temporary << json_pipe_test::converts_to_anything{};
    EXPECT_EQ(by_name.got, "anything");
    EXPECT_EQ(as_a_temporary.got, "anything");
#if !defined(_MSC_VER) || defined(__clang__)
    json_pipe_test::takes_a_string_view_alone by_const_name;
    by_const_name << std::as_const(anything);
    EXPECT_EQ(by_const_name.got, "anything");
#endif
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
 * @brief pipe.h's operators stand in the global namespace: they are candidates for such an expression of a program's.
 *        Neither asks anything of an incomplete operand -- nothing is deduced from it, and it converts to nothing --,
 *        and both read a stream whose class is incomplete as no async io object. 3.3.0 compiled both.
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
