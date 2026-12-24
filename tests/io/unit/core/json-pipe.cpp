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

// In the GLOBAL namespace, as a program's own declarations: pipe.h's operator stands there too, and is a candidate for
// each `stream << operand` written below while the class it meets is declared and not yet defined.
struct json_pipe_declared_operand;
std::ostream &operator<<(std::ostream &, json_pipe_declared_operand const &);
inline std::ostream &
json_pipe_send(std::ostream &os, json_pipe_declared_operand const &operand) {
    return os << operand; // the program's own operator: nothing is asked of the bases of a class that is incomplete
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

// A named namespace: the datagram object is handed to framework templates (qb/scripts/check-coro-fixture-linkage.py).
namespace json_pipe_test {

using pipe = qb::allocator::pipe<char>;

/// A class of an application's built on the pipe, and one whose pipe base is private: a pipe to nobody else.
struct framed : pipe {};
struct hidden : private pipe {};

/// A class that holds a pipe and converts to it, and one whose conversion BUILDS a pipe.
struct holds_a_pipe {
    operator pipe const &() const {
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

/// A datagram object, never started: what its `<<` returns is the datagram as it is built.
class datagram_object : public qb::io::use<datagram_object>::udp::server {
public:
    using Protocol = qb::protocol::text::command<datagram_object>;
    void
    on(Protocol::message &&) {}
};
using datagram = std::remove_cvref_t<decltype(std::declval<datagram_object &>() << 1)>;

/// Whether pipe.h's operator takes `Operand` sent into `Stream`. Asked of that operator alone -- the template of the
/// global namespace, named with its two arguments: no member `operator<<` of the stream is a candidate, nor any other
/// `operator<<` of the global namespace (`qb/json.h` has one for `qb::jsonb`, which a `qb::json` converts to).
template <typename Stream, typename Operand>
concept taken_by_the_pipes_operator = requires(Stream &stream, Operand const &operand) { ::operator<< <Stream, Operand>(stream, operand); };

// a pipe, and a class derived from it, sent into a stream
static_assert(taken_by_the_pipes_operator<std::ostream, pipe>);
static_assert(taken_by_the_pipes_operator<std::ostream, framed>);
static_assert(taken_by_the_pipes_operator<std::ostringstream, framed>);
// a class whose own conversion yields a pipe it holds
static_assert(taken_by_the_pipes_operator<std::ostream, std::reference_wrapper<pipe>>);
static_assert(taken_by_the_pipes_operator<std::ostream, std::reference_wrapper<const pipe>>);
static_assert(taken_by_the_pipes_operator<std::ostream, holds_a_pipe>);
// what a conversion BUILDS is no pipe a class holds -- the shape MSVC reads a qb::json as, which this keeps out --;
// nor is a class whose pipe base is private, nor one that is not defined: nothing is asked of its bases
static_assert(!taken_by_the_pipes_operator<std::ostream, qb::json>);
static_assert(!taken_by_the_pipes_operator<std::ostream, builds_a_pipe>);
static_assert(!taken_by_the_pipes_operator<std::ostream, hidden>);
static_assert(!taken_by_the_pipes_operator<std::ostream, json_pipe_never_defined>);
// a stream whose class is not defined is asked nothing of its bases either: it is no async io object
static_assert(taken_by_the_pipes_operator<json_pipe_never_defined, pipe>);
// never into a pipe nor an async io object: each has an operator<< of its own
static_assert(!taken_by_the_pipes_operator<pipe, pipe>);
static_assert(!taken_by_the_pipes_operator<pipe, framed>);
static_assert(!taken_by_the_pipes_operator<pipe, std::reference_wrapper<pipe>>);
static_assert(!taken_by_the_pipes_operator<datagram_object, pipe>);
static_assert(!taken_by_the_pipes_operator<datagram_object, framed>);
// the datagram a datagram object builds: a candidate for a pipe, as it was -- the datagram's own operator<< for a pipe
// beats it --, never for anything else, where nothing would and the compilers did not agree
static_assert(taken_by_the_pipes_operator<datagram, pipe>);
static_assert(!taken_by_the_pipes_operator<datagram, framed>);
static_assert(!taken_by_the_pipes_operator<const datagram, framed>);
static_assert(!taken_by_the_pipes_operator<datagram, std::reference_wrapper<pipe>>);

} // namespace json_pipe_test

/**
 * @test A class derived from the pipe is sent into a stream as the pipe is: its octets.
 * @brief pipe.h's free `operator<<(stream &, Pipe const &)` takes a class derived from `pipe<char>`, as it did until
 *        3.3.0, when its pipe was a parameter of type `pipe<char> const &`: by a name, by a const name, and as what
 *        is handed over with `std::move`. What it does not take is read by the `static_assert`s above, with no run:
 *        a `qb::json` and a class whose conversion builds a pipe, a class whose pipe base is private, a pipe and an
 *        async io object as the stream -- each has an `operator<<` of its own --, and anything but a pipe sent into
 *        the datagram a datagram object builds: with this operator a candidate there for a class derived from the
 *        pipe, g++ read `*this << a << b << derived` as ambiguous, clang and clang-cl took the datagram's own
 *        operator, and cl this one.
 */
TEST(JsonPipe, AClassDerivedFromThePipeIsSentIntoAStreamAsItsOctets) {
    json_pipe_test::framed derived;
    derived << "abc" << 7;
    json_pipe_test::framed moved;
    moved << "moved";

    std::ostringstream by_name, by_const_name, handed_over;
    by_name << derived;
    by_const_name << std::as_const(derived);
    handed_over << std::move(moved);
    EXPECT_EQ(by_name.str(), "abc7");
    EXPECT_EQ(by_const_name.str(), "abc7");
    EXPECT_EQ(handed_over.str(), "moved");

    by_name << '/' << derived << '/'; // in a chain: the stream is returned
    EXPECT_EQ(by_name.str(), "abc7/abc7/");
}

/**
 * @test What converts to a pipe it holds is sent into a stream as that pipe: `std::ref`, `std::cref`, a class's own
 *       conversion.
 * @brief 3.3.0 sent them through the conversion its parameter allowed. The operand is deduced now, and taken when it
 *        binds to a `pipe<char> const volatile &` -- the pipe itself, a base, or the pipe a conversion yields --, a
 *        reference no temporary binds to: a conversion that BUILDS a pipe is left out, which is how MSVC reads a
 *        `qb::json`.
 */
TEST(JsonPipe, WhatConvertsToAPipeItHoldsIsSentIntoAStreamAsItsOctets) {
    qb::allocator::pipe<char> pipe;
    pipe << "abc" << 7;
    json_pipe_test::holds_a_pipe holder;
    holder.held << "held";

    std::ostringstream by_ref, by_cref, by_conversion, by_const_conversion, by_temporary;
    by_ref << std::ref(pipe);
    by_cref << std::cref(pipe);
    by_conversion << holder;
    by_const_conversion << std::as_const(holder);
    by_temporary << json_pipe_test::holds_a_pipe{};
    EXPECT_EQ(by_ref.str(), "abc7");
    EXPECT_EQ(by_cref.str(), "abc7");
    EXPECT_EQ(by_conversion.str(), "held");
    EXPECT_EQ(by_const_conversion.str(), "held");
    EXPECT_EQ(by_temporary.str(), "");

    by_ref << '/' << std::ref(pipe) << '/' << holder; // in a chain: the stream is returned
    EXPECT_EQ(by_ref.str(), "abc7/abc7/held");
}

/**
 * @test A program's `stream << operand` written where the operand's class, or the stream's, is declared and not
 *       defined compiles and reaches the operator the program meant.
 * @brief pipe.h's operator stands in the global namespace: it is a candidate for such an expression of a program's.
 *        It asks whether the operand binds to a pipe, which asks nothing of the bases of an incomplete class -- a
 *        question about its bases would be an error there --, and whether the stream is an async io object, which
 *        reads an incomplete class as none. 3.3.0 compiled both.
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
