/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/protocol/protocol-base-framing.cpp
 * @brief `qb::protocol::base` framing primitives — byte/bytes-terminated + size-as-header.
 *
 * The framing primitives in qb/io/protocol/base.h are the building blocks every higher protocol
 * (text, json, http) composes: `byte_terminated<_IO_,Byte>` frames on a single delimiter,
 * `bytes_terminated<_IO_,Trait>` on a delimiter sequence, and `size_as_header<_IO_,Size>` on a
 * fixed-width length prefix (with network-byte-order conversion for 2- and 4-byte widths). They are
 * driven here against a trivial in-memory probe whose `in()` is a plain pipe — NO socket, NO event
 * loop — so it is a strict `unit` test of the parsing arithmetic.
 *
 * Split from system/test-buffered-io.cpp (ProtocolBase.*). Strengthened:
 *   - the size-as-header coverage spans the 1/2/4-byte widths AND adds an 8-byte (`uint64_t`)
 *     header (which takes base.h's raw, non-byteswapped path);
 *   - at-boundary / one-over framing is pinned: a header arriving exactly across a chunk split, a
 *     payload that is one byte short (no frame) then exactly complete (one frame).
 */

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async/buffered_io.h>
#include <qb/io/protocol/base.h>

namespace {

// Minimal `_IO_` for the framing protocols: an input pipe + the base_io_t typedef the AProtocol
// layer keys on. (buffered_io supplies base_io_t but not in(); a probe provides its own in().)
class ProtocolProbe {
    qb::allocator::pipe<char> _in;

public:
    using base_io_t = qb::io::async::buffered_io<ProtocolProbe>;

    qb::allocator::pipe<char> &
    in() noexcept {
        return _in;
    }

    void
    append(std::string_view data) {
        _in << data;
    }
};

// 4-byte sequence delimiter trait (HTTP header terminator).
struct DoubleCrLf {
    static constexpr char _EndBytes[] = "\r\n\r\n";
};
constexpr char DoubleCrLf::_EndBytes[];

class LineTerminatedProtocol : public qb::protocol::base::byte_terminated<ProtocolProbe, '\n'> {
public:
    using byte_terminated::byte_terminated;
    void
    onMessage(std::size_t) noexcept final {}
};

class HeaderTerminatedProtocol : public qb::protocol::base::bytes_terminated<ProtocolProbe, DoubleCrLf> {
public:
    using bytes_terminated::bytes_terminated;
    void
    onMessage(std::size_t) noexcept final {}
};

template <typename Size>
class SizeHeaderProtocol : public qb::protocol::base::size_as_header<ProtocolProbe, Size> {
public:
    using qb::protocol::base::size_as_header<ProtocolProbe, Size>::size_as_header;
    void
    onMessage(std::size_t) noexcept final {}
};

// Append a header value (in its on-the-wire byte form) to a probe.
template <typename Header>
void
append_header(ProtocolProbe &probe, const Header &header) {
    probe.append(std::string_view{reinterpret_cast<const char *>(&header), sizeof(header)});
}

} // namespace

// =============================================================================
// byte_terminated / bytes_terminated — delimiter scan, offset resume, shiftSize
// =============================================================================

/**
 * @test The single-byte and sequence terminators locate a frame across partial appends, resume the
 *       delimiter scan from the saved offset, and `shiftSize` strips the delimiter.
 * @brief Folded from ProtocolBase.ByteAndSequenceTerminatorsTrackOffsetsAndReset.
 */
TEST(ProtocolBaseFraming, ByteAndSequenceTerminatorsTrackOffsetsAndReset) {
    ProtocolProbe          probe;
    LineTerminatedProtocol line_protocol{probe};

    probe.append("partial");
    EXPECT_EQ(line_protocol.getMessageSize(), 0u) << "no '\\n' yet";
    probe.append("-line\nnext");
    EXPECT_EQ(line_protocol.getMessageSize(), 13u) << "frame ends at the '\\n' (inclusive of delimiter)";
    EXPECT_EQ(line_protocol.shiftSize(13u), 12u) << "shiftSize strips the 1-byte delimiter";
    EXPECT_EQ(line_protocol.shiftSize(0u), 0u);

    line_protocol.reset();
    probe.in().reset();
    probe.append("abc\r\n\r\ntrailer");

    HeaderTerminatedProtocol header_protocol{probe};
    EXPECT_EQ(header_protocol.getMessageSize(), 7u) << "frame ends after the 4-byte CRLFCRLF";
    EXPECT_EQ(header_protocol.shiftSize(7u), 3u) << "shiftSize strips the 4-byte delimiter";
    EXPECT_EQ(header_protocol.shiftSize(2u), 0u);

    header_protocol.reset();
    probe.in().reset();
    probe.append("abc");
    EXPECT_EQ(header_protocol.getMessageSize(), 0u);
    probe.append("defgh");
    EXPECT_EQ(header_protocol.getMessageSize(), 0u) << "still no full delimiter sequence";
}

/**
 * @test An input emptied under a message that was only partly received, then filled with less, is searched from its start.
 * @brief A program refuses a message that grows too long by emptying its input in `on(event::pending_read)`, and does not
 *        reset the protocol (Huly QB-1407).
 */
template <typename Protocol>
static void
a_shorter_input_is_searched_from_its_start(std::string_view const end) {
    for (std::size_t const searched : {std::size_t{5}, std::size_t{16}, std::size_t{17}, std::size_t{70}, std::size_t{5000}}) {
        for (std::size_t length = 0; length + end.size() < searched && length <= 80; ++length) {
            SCOPED_TRACE(::testing::Message() << searched << " octets searched, then a message of " << length);
            ProtocolProbe probe;
            Protocol      protocol{probe};
            probe.append(std::string(searched, 'x'));
            ASSERT_EQ(protocol.getMessageSize(), 0u);
            probe.in().reset();
            ASSERT_EQ(protocol.getMessageSize(), 0u) << "nothing received";
            probe.append(std::string(length, 'y'));
            ASSERT_EQ(protocol.getMessageSize(), 0u) << "no delimiter yet";
            probe.append(end);
            probe.append("z");
            ASSERT_EQ(protocol.getMessageSize(), length + end.size());
            ASSERT_EQ(protocol.shiftSize(length + end.size()), length);
        }
        // Emptied and filled between two searches: told apart while less is there than what was searched.
        if (searched <= 2 * end.size())
            continue;
        ProtocolProbe probe;
        Protocol      protocol{probe};
        probe.append(std::string(searched, 'x'));
        ASSERT_EQ(protocol.getMessageSize(), 0u);
        probe.in().reset();
        probe.append(end);
        ASSERT_EQ(protocol.getMessageSize(), end.size()) << searched << " octets searched, then an empty message";
    }
}

TEST(ProtocolBaseFraming, AShorterInputIsSearchedFromItsStart) {
    a_shorter_input_is_searched_from_its_start<LineTerminatedProtocol>("\n");
    a_shorter_input_is_searched_from_its_start<HeaderTerminatedProtocol>("\r\n\r\n");
}

// =============================================================================
// size_as_header — zero-size rejection + Header() capacity guard
// =============================================================================

/**
 * @test A zero-size header marks the protocol not-ok; `Header()` rejects payloads that overflow the
 *       width and round-trips a 4-byte header through network byte order.
 * @brief Folded from ProtocolBase.SizeHeaderRejectsZeroAndChecksHeaderCapacity.
 */
TEST(ProtocolBaseFraming, SizeHeaderRejectsZeroAndChecksHeaderCapacity) {
    ProtocolProbe                     probe;
    SizeHeaderProtocol<std::uint16_t> protocol{probe};

    const std::uint16_t zero = 0;
    append_header(probe, zero);
    EXPECT_EQ(protocol.getMessageSize(), 0u);
    EXPECT_FALSE(protocol.ok()) << "a zero-length frame is a protocol error";

    // Header() throws when the payload exceeds the header width.
    auto make_too_large_header = [] {
        return SizeHeaderProtocol<std::uint8_t>::Header(256u);
    };
    EXPECT_THROW({ [[maybe_unused]] auto &&discarded_ = make_too_large_header(); }, std::runtime_error);

    // A 1-byte header is the raw value.
    EXPECT_EQ(SizeHeaderProtocol<std::uint8_t>::Header(7u), 7u);

    // A 4-byte header is htonl'd; ntohl recovers it.
    const auto header = SizeHeaderProtocol<std::uint32_t>::Header(7u);
    EXPECT_EQ(ntohl(header), 7u);

    protocol.reset();
}

// =============================================================================
// size_as_header — 1/2/4-byte widths across partial frames (at-boundary)
// =============================================================================

/**
 * @test A 1-byte and a 4-byte header both frame correctly when the header and payload arrive in
 *       separate chunks, including the header split mid-way.
 * @brief Folded from ProtocolBase.SizeHeaderHandlesOneAndFourByteHeadersAcrossPartialFrames.
 */
TEST(ProtocolBaseFraming, SizeHeaderHandlesOneAndFourByteWidthsAcrossPartialFrames) {
    // 1-byte header announcing a 3-byte payload.
    {
        ProtocolProbe                    probe;
        SizeHeaderProtocol<std::uint8_t> protocol{probe};
        const auto                       header = SizeHeaderProtocol<std::uint8_t>::Header(3u);

        append_header(probe, header);
        EXPECT_EQ(protocol.shiftSize(), sizeof(header)) << "shiftSize() reports the header width";
        EXPECT_EQ(protocol.getMessageSize(), 0u) << "header consumed, payload not yet present";
        EXPECT_EQ(probe.in().size(), 0u) << "the header byte was freed from the front";

        probe.append("ab");
        EXPECT_EQ(protocol.getMessageSize(), 0u) << "2 of 3 payload bytes — no frame";
        probe.append("c");
        EXPECT_EQ(protocol.getMessageSize(), 3u) << "exactly 3 payload bytes — one frame";

        protocol.reset();
    }

    // 4-byte header arriving split across two appends.
    {
        ProtocolProbe                     probe;
        SizeHeaderProtocol<std::uint32_t> protocol{probe};
        const auto                        header = SizeHeaderProtocol<std::uint32_t>::Header(4u);
        const std::string_view            header_view{reinterpret_cast<char const *>(&header), sizeof(header)};

        probe.append(header_view.substr(0u, 2u)); // first half of the header
        EXPECT_EQ(protocol.getMessageSize(), 0u) << "header incomplete";
        probe.append(header_view.substr(2u)); // second half
        EXPECT_EQ(protocol.getMessageSize(), 0u) << "header complete, payload absent";
        EXPECT_EQ(probe.in().size(), 0u);

        probe.append("data");
        EXPECT_EQ(protocol.getMessageSize(), 4u);
        EXPECT_TRUE(protocol.ok());
    }
}

// =============================================================================
// size_as_header — 2-byte + 8-byte widths, at-boundary / one-over
// =============================================================================

/**
 * @test A 2-byte (network-order) header frames at the exact boundary, and one byte short yields no
 *       frame.
 * @brief The 2-byte ntohs path was only exercised via the zero-rejection case;
 *        here it frames a real payload and the at-boundary / one-short edges are pinned.
 */
TEST(ProtocolBaseFraming, SizeHeaderTwoByteWidthAtBoundaryAndOneShort) {
    ProtocolProbe                     probe;
    SizeHeaderProtocol<std::uint16_t> protocol{probe};
    const auto                        header = SizeHeaderProtocol<std::uint16_t>::Header(5u);
    EXPECT_EQ(ntohs(header), 5u);

    append_header(probe, header);
    EXPECT_EQ(protocol.getMessageSize(), 0u) << "header consumed; payload absent";
    EXPECT_EQ(probe.in().size(), 0u);

    probe.append("1234"); // one byte short of the announced 5
    EXPECT_EQ(protocol.getMessageSize(), 0u) << "4 of 5 payload bytes — no frame";
    probe.append("5"); // exactly at the boundary
    EXPECT_EQ(protocol.getMessageSize(), 5u) << "the fifth byte completes the frame";
    EXPECT_TRUE(protocol.ok());
}

/**
 * @test An 8-byte (`uint64_t`) header frames correctly. base.h takes the raw (non-byteswapped) path
 *       for widths other than 2/4, so `Header()` returns the host-order value verbatim.
 * @brief Adds the 8-byte width that the original suite never covered, pinning
 *        base.h's `else` branch (no ntoh/hton). The header and payload are appended together to
 *        prove the frame is produced once the full message is present.
 */
TEST(ProtocolBaseFraming, SizeHeaderEightByteWidthFramesViaRawPath) {
    // base.h's Header() for an 8-byte width returns the value unchanged (raw path).
    EXPECT_EQ(SizeHeaderProtocol<std::uint64_t>::Header(6u), 6u);

    ProtocolProbe                     probe;
    SizeHeaderProtocol<std::uint64_t> protocol{probe};
    const auto                        header = SizeHeaderProtocol<std::uint64_t>::Header(6u);

    append_header(probe, header);
    EXPECT_EQ(protocol.shiftSize(), sizeof(std::uint64_t));
    EXPECT_EQ(protocol.getMessageSize(), 0u) << "8-byte header consumed; payload absent";
    EXPECT_EQ(probe.in().size(), 0u);

    probe.append("abcde"); // one short
    EXPECT_EQ(protocol.getMessageSize(), 0u);
    probe.append("f"); // exactly 6
    EXPECT_EQ(protocol.getMessageSize(), 6u);
    EXPECT_TRUE(protocol.ok());
}

// =============================================================================
// size_as_header — a message, and its header, cut anywhere by the reads
// =============================================================================

namespace {

// Three messages of `length`, 1 and `length` octets behind their headers, received in two reads cut at `cut`, or an octet a read
// when `cut` is past the end. Each comes once, whole, as soon as its last octet does.
template <typename Size>
void
read_sized(const std::size_t length, const std::size_t cut) {
    std::string              text;
    std::vector<std::size_t> ends; // the octets received when each message is
    for (const std::size_t size : {length, std::size_t{1}, length}) {
        const Size header = SizeHeaderProtocol<Size>::Header(size);
        text.append(reinterpret_cast<const char *>(&header), sizeof header);
        for (std::size_t i = 0; i < size; ++i)
            text.push_back(static_cast<char>('a' + (i + ends.size()) % 26));
        ends.push_back(text.size());
    }
    ProtocolProbe            probe;
    SizeHeaderProtocol<Size> protocol{probe};
    std::size_t              received = 0;
    std::size_t              message  = 0;
    while (received < text.size()) {
        const std::size_t until = cut > text.size() ? received + 1 : received < cut ? cut : text.size();
        probe.append(std::string_view(text).substr(received, until - received));
        received = until;
        while (const std::size_t size = protocol.getMessageSize()) {
            ASSERT_LT(message, ends.size());
            ASSERT_GE(received, ends[message]) << "message " << message << " told before its last octet";
            ASSERT_EQ(size, message == 1 ? 1 : length) << "message " << message;
            ASSERT_EQ(std::string_view(probe.in().begin(), size), std::string_view(text).substr(ends[message] - size, size));
            probe.in().free_front(size);
            ++message;
        }
        ASSERT_TRUE(protocol.ok());
        ASSERT_TRUE(message == ends.size() || received < ends[message]) << "message " << message << " held back";
    }
    ASSERT_EQ(message, ends.size());
    ASSERT_EQ(probe.in().size(), 0u);
}

template <typename Size>
void
read_sized_at_every_cut() {
    for (const std::size_t length : {std::size_t{1}, std::size_t{2}, std::size_t{7}, std::size_t{8}, std::size_t{31}, std::size_t{200}}) {
        const std::size_t whole = 3 * sizeof(Size) + 2 * length + 1;
        for (std::size_t cut = 0; cut <= whole + 1; ++cut)
            ASSERT_NO_FATAL_FAILURE(read_sized<Size>(length, cut))
                << "headers of " << sizeof(Size) << ", messages of " << length << ", cut at " << cut;
    }
}

} // namespace

/**
 * @test Messages behind a size of 1, 2, 4 or 8 octets come once, whole and in order wherever a read cuts them -- in a header,
 *       in a message, between the two -- and when the octets come one by one.
 */
TEST(ProtocolBaseFraming, AMessageBehindItsSizeIsFramedWhereverTheReadsCutIt) {
    read_sized_at_every_cut<std::uint8_t>();
    read_sized_at_every_cut<std::uint16_t>();
    read_sized_at_every_cut<std::uint32_t>();
    read_sized_at_every_cut<std::uint64_t>();
}

namespace {
// A custom buffer can end in a sentinel. It need not expose a size or support end() - begin().
struct SentinelProbe {
    using base_io_t = qb::io::async::buffered_io<SentinelProbe>;
    struct End {
        const char *limit;
        bool
        operator==(const char *it) const noexcept {
            return it == limit;
        }
    };
    struct Input {
        std::string_view data;
        const char *
        begin() const noexcept {
            return data.data();
        }
        End
        end() const noexcept {
            return {data.data() + data.size()};
        }
    } input;
    Input &
    in() noexcept {
        return input;
    }
};

class SentinelLine : public qb::protocol::base::byte_terminated<SentinelProbe, '\n'> {
public:
    using byte_terminated::byte_terminated;
    void
    onMessage(std::size_t) noexcept final {}
};

} // namespace

/**
 * @test Resuming a short frame must also work when a custom buffer ends in an unsized sentinel.
 */
TEST(ProtocolBaseFraming, ByteTerminatorWorksWithAnUnsizedSentinel) {
    SentinelProbe probe;
    SentinelLine  line{probe};
    probe.in().data = "abc";
    EXPECT_EQ(line.getMessageSize(), 0u);
    probe.in().data = "abc\nnext";
    EXPECT_EQ(line.getMessageSize(), 4u);
    probe.in().data = "\n";
    EXPECT_EQ(line.getMessageSize(), 1u);
    probe.in().data = "left";
    EXPECT_EQ(line.getMessageSize(), 0u);
    line.reset();
    probe.in().data = "x\n";
    EXPECT_EQ(line.getMessageSize(), 2u);
}

/**
 * @test A scan across the inline prefix and a longer tail must count the delimiter once, even
 *       when every split in a frame is tried or a previous frame was consumed at a nonzero offset.
 */
TEST(ProtocolBaseFraming, AByteTerminatorCanArriveAtAnySplitAfterAPreviousFrame) {
    for (std::size_t length = 0; length <= 32; ++length) {
        const auto text = std::string(length, 'x') + "\n";
        for (std::size_t split = 0; split < text.size(); ++split) {
            ProtocolProbe          probe;
            LineTerminatedProtocol line{probe};
            probe.append("a\n");
            probe.append(std::string_view(text).substr(0, split));
            ASSERT_EQ(line.getMessageSize(), 2u);
            probe.in().free_front(2u);
            ASSERT_EQ(line.getMessageSize(), 0u);
            ASSERT_EQ(line.getMessageSize(), 0u);
            probe.append(std::string_view(text).substr(split));
            probe.append("b\n");
            ASSERT_EQ(line.getMessageSize(), text.size());
            probe.in().free_front(text.size());
            EXPECT_EQ(line.getMessageSize(), 2u);
        }
    }
}

namespace {

template <char Delimiter>
class DelimitedProtocol : public qb::protocol::base::byte_terminated<ProtocolProbe, Delimiter> {
public:
    using qb::protocol::base::byte_terminated<ProtocolProbe, Delimiter>::byte_terminated;
    void
    onMessage(std::size_t) noexcept final {}
};

// The octets a delimiter differs from by one bit, the highest among them, and others that are none.
template <char Delimiter>
char
filler(std::size_t i) {
    constexpr char other[] = {
        static_cast<char>(Delimiter ^ 1), static_cast<char>(Delimiter ^ '\x80'), static_cast<char>(Delimiter ^ '\x7f'), 'x'
    };
    return other[i % 4];
}

// `length` octets that hold no delimiter.
template <char Delimiter>
std::string
no_delimiter(std::size_t length) {
    std::string text(length, '\0');
    for (std::size_t i = 0; i < length; ++i)
        text[i] = filler<Delimiter>(i);
    EXPECT_EQ(text.find(Delimiter), std::string::npos);
    return text;
}

// `text`, which holds no delimiter, with one at `at` and another at `behind`, not before it (none where a place is past the
// end), read whole and then message by message: a message ends at each. The text is given back as it was: it is made once for
// all the places of a length, where making it anew for each was most of what these cases cost. The input ends where the pipe's
// storage does, so an octet read past it is past the allocation.
template <char Delimiter>
void
read_whole(std::string &text, std::size_t at, std::size_t behind) {
    const std::size_t length = text.size();
    for (const std::size_t place : {at, behind})
        if (place < length)
            text[place] = Delimiter;
    ProtocolProbe                probe;
    DelimitedProtocol<Delimiter> protocol{probe};
    auto                        &pipe = probe.in();
    static_cast<void>(pipe.allocate_back(length + 1)); // the storage
    pipe.reset();
    const std::size_t before = pipe.capacity() - length;
    static_cast<void>(pipe.allocate_back(before));
    pipe.free_front(before);
    probe.append(text);
    ASSERT_EQ(pipe.end(), pipe.data() + pipe.capacity());
    std::size_t read = 0;
    for (const std::size_t place : {at, behind}) {
        if (place < read || place >= length)
            continue; // the two are one, or there is none
        const std::size_t message = place + 1 - read;
        ASSERT_EQ(protocol.getMessageSize(), message) << length << " octets, delimiters at " << at << " and " << behind;
        pipe.free_front(message);
        read = place + 1;
    }
    ASSERT_EQ(protocol.getMessageSize(), 0u) << length << " octets, delimiters at " << at << " and " << behind;
    ASSERT_EQ(protocol.getMessageSize(), 0u) << length << " octets asked again, delimiters at " << at << " and " << behind;
    for (const std::size_t place : {at, behind})
        if (place < length)
            text[place] = filler<Delimiter>(place);
}

template <char Delimiter>
void
read_every_place(std::size_t longest) {
    for (std::size_t length = 0; length <= longest; ++length) {
        auto text = no_delimiter<Delimiter>(length);
        for (std::size_t at = 0; at <= length; ++at)
            for (const std::size_t distance : {std::size_t{0}, std::size_t{1}, std::size_t{7}, std::size_t{16}, std::size_t{65}})
                ASSERT_NO_FATAL_FAILURE(read_whole<Delimiter>(text, at, at + distance));
    }
}

} // namespace

/**
 * @test The first delimiter is found at every place of every read of up to 160 octets, whatever its value, and no octet
 *       past the read is looked at.
 */
TEST(ProtocolBaseFraming, AByteTerminatorIsFoundAtEveryPlaceOfAReadOfAnyLength) {
    read_every_place<'\n'>(160);
    read_every_place<'\0'>(160);
    read_every_place<'\xff'>(160);
    read_every_place<'\x80'>(80);
}

/**
 * @test The same in reads of kilobytes, about the lengths where a search by blocks leaves for the C library's.
 */
TEST(ProtocolBaseFraming, AByteTerminatorIsFoundAtEveryPlaceOfALongRead) {
    for (const std::size_t length :
         {std::size_t{1024}, std::size_t{4096}, std::size_t{4180}, std::size_t{4181}, std::size_t{4300}, std::size_t{70000}}) {
        auto lines = no_delimiter<'\n'>(length);
        for (std::size_t at = 0; at <= length; at += at + 200 < length && at > 200 ? 61 : 1)
            ASSERT_NO_FATAL_FAILURE(read_whole<'\n'>(lines, at, at + 3));
        auto others = no_delimiter<'\xff'>(length);
        for (std::size_t at = 4096 - 80; at < length && at < 4096 + 200; ++at)
            ASSERT_NO_FATAL_FAILURE(read_whole<'\xff'>(others, at, at));
    }
}

/**
 * @test A message whose octets arrive in two reads, cut at every place, is found with the search resumed: each octet of
 *       the first read is known to hold no delimiter, and the protocol starts afresh for the message behind.
 */
TEST(ProtocolBaseFraming, AByteTerminatorIsFoundWhereverTheReadsCutALongerMessage) {
    for (const std::string &behind : {std::string("b\n"), "b\n" + std::string(300, 'y') + "\n"})
        for (std::size_t length = 33; length <= 150; ++length) {
            const auto text = std::string(length, 'x') + "\n";
            for (std::size_t split = 0; split <= length; ++split) {
                ProtocolProbe          probe;
                LineTerminatedProtocol line{probe};
                probe.append(std::string_view(text).substr(0, split));
                ASSERT_EQ(line.getMessageSize(), 0u);
                probe.append(std::string_view(text).substr(split));
                probe.append(behind);
                ASSERT_EQ(line.getMessageSize(), text.size()) << length << " octets cut at " << split;
                probe.in().free_front(text.size());
                ASSERT_EQ(line.getMessageSize(), 2u) << length << " octets cut at " << split;
            }
        }
}

/**
 * @test An octet searched once is not searched again: a search with no delimiter in the octets received resumes after them.
 * @brief A message that comes in many short reads is searched in a time proportional to its length: searched from its first
 *        octet at each read, it takes the square. The answers are the same either way, and nothing else shows it: a delimiter is
 *        written here over an octet already searched, and must not be seen.
 */
TEST(ProtocolBaseFraming, AByteTerminatorIsSearchedInTheOctetsReceivedSinceTheLastSearch) {
    for (const std::size_t held :
         {std::size_t{1}, std::size_t{7}, std::size_t{8}, std::size_t{16}, std::size_t{40}, std::size_t{64}, std::size_t{65}, std::size_t{100},
          std::size_t{5000}})
        for (const std::size_t more : {std::size_t{0}, std::size_t{3}, std::size_t{15}, std::size_t{16}, std::size_t{100}, std::size_t{5000}}) {
            ProtocolProbe          probe;
            LineTerminatedProtocol line{probe};
            probe.append(std::string(held, 'x'));
            ASSERT_EQ(line.getMessageSize(), 0u);
            probe.in().begin()[held / 2] = '\n';
            ASSERT_EQ(line.getMessageSize(), 0u) << "the " << held << " octets held were searched again";
            probe.append(std::string(more, 'y'));
            ASSERT_EQ(line.getMessageSize(), 0u) << "the " << held << " octets held were searched with the " << more << " behind them";
            probe.in().begin()[held + more - 1] = '\n';
            ASSERT_EQ(line.getMessageSize(), 0u) << "the " << more << " octets received second were searched again";
            probe.append("zz\n");
            ASSERT_EQ(line.getMessageSize(), held + more + 3) << held << " octets, " << more << ", then a message's last";
        }
}

namespace {

// Each octet of a block of `N` against `end`, one octet at a time, and the mask `Blocks` answers for the same octets. The
// block ends with its allocation.
template <std::size_t N, unsigned Bits, typename Compare>
void
compare_every_octet(const char end, Compare compare) {
    const char near_misses[] = {
        static_cast<char>(end ^ 1), static_cast<char>(end + 1), static_cast<char>(end ^ '\x80'), static_cast<char>(~end)
    };
    for (const char other : near_misses)
        for (std::size_t first = 0; first <= N; ++first)
            for (std::size_t second = first; second <= N; ++second) {
                const auto block = std::make_unique<char[]>(N);
                for (std::size_t i = 0; i < N; ++i)
                    block[i] = i == first || i == second ? end : other;
                const auto          mask     = static_cast<std::uint64_t>(compare(block.get(), end));
                const std::uint64_t each     = (std::uint64_t{1} << Bits) - 1;
                std::uint64_t       expected = 0;
                for (std::size_t i = 0; i < N; ++i)
                    if (block[i] == end)
                        expected |= each << (i * Bits);
                ASSERT_EQ(mask, expected) << "blocks of " << N << ", delimiter " << static_cast<int>(end) << " at " << first << " and "
                                          << second;
            }
}

template <typename Blocks>
void
compare_blocks() {
    for (const char end : {'\n', '\0', '\xff', '\x80', '\x7f', '\x01'}) {
        ASSERT_NO_FATAL_FAILURE((compare_every_octet<8, Blocks::eight_bits>(end, [](auto... args) { return Blocks::eight(args...); })));
        ASSERT_NO_FATAL_FAILURE((compare_every_octet<16, Blocks::sixteen_bits>(end, [](auto... args) { return Blocks::sixteen(args...); })));
        for (std::size_t at = 0; at <= 64; ++at) {
            const auto block = std::make_unique<char[]>(64);
            for (std::size_t i = 0; i < 64; ++i)
                block[i] = i == at ? end : static_cast<char>(end ^ 1);
            ASSERT_EQ(Blocks::any_of_64(block.get(), end), at != 64) << "delimiter " << static_cast<int>(end) << " at " << at;
        }
    }
}

} // namespace

/**
 * @test A block compare answers for each of its octets, whatever the delimiter and its neighbours, with the vectors of the
 *       build's architecture and with the arithmetic any other one uses.
 */
TEST(ProtocolBaseFraming, ABlockCompareAnswersForEachOfItsOctets) {
    ASSERT_NO_FATAL_FAILURE(compare_blocks<qb::detail::octet_blocks>());
    ASSERT_NO_FATAL_FAILURE(compare_blocks<qb::detail::portable_octet_blocks>());
}

namespace {

// A custom buffer that tells its size.
struct SizedProbe {
    using base_io_t = qb::io::async::buffered_io<SizedProbe>;
    std::string_view input;
    std::string_view &
    in() noexcept {
        return input;
    }
};
class SizedLine : public qb::protocol::base::byte_terminated<SizedProbe, '\n'> {
public:
    using byte_terminated::byte_terminated;
    void
    onMessage(std::size_t) noexcept final {}
};

// A custom buffer whose octets stay in place, `held` of them the message's: a search that goes past those it holds reads
// octets of the array.
struct fixed_octets {
    char        octets[64]{};
    std::size_t held = 0;
    void
    assign(std::string_view text) noexcept {
        held = text.copy(octets, sizeof octets);
    }
    [[nodiscard]] std::size_t
    size() const noexcept {
        return held;
    }
};

// Its end is compared with, not subtracted: `size()` alone tells how much it holds.
struct unsized_end_octets : fixed_octets {
    struct sentinel {
        const char *end;
        friend bool
        operator==(const char *at, const sentinel &self) noexcept {
            return at >= self.end;
        }
    };
    [[nodiscard]] const char *
    begin() const noexcept {
        return octets;
    }
    [[nodiscard]] sentinel
    end() const noexcept {
        return {octets + held};
    }
};

// Its positions are subtracted, and the distance is unsigned.
struct unsigned_distance_octets : fixed_octets {
    struct position {
        const unsigned_distance_octets *in;
        std::size_t                     at;
                                        operator const void *() const noexcept {
            return in->octets + std::min(at, sizeof in->octets - 2);
        }
        position &
        operator++() noexcept {
            ++at;
            return *this;
        }
        friend position
        operator+(position from, std::integral auto count) noexcept {
            return {from.in, from.at + static_cast<std::size_t>(count)};
        }
        friend std::size_t
        operator-(const position &last, const position &first) noexcept {
            return last.at - first.at;
        }
        // Past the array a position is the end, whichever it is compared with: a search that missed its end stops there.
        friend bool
        operator==(const position &one, const position &other) noexcept {
            return one.at == other.at || one.at >= sizeof one.in->octets;
        }
    };
    [[nodiscard]] position
    begin() const noexcept {
        return {this, 0};
    }
    [[nodiscard]] position
    end() const noexcept {
        return {this, held};
    }
};

template <typename Octets>
struct CustomProbe {
    using base_io_t = qb::io::async::buffered_io<CustomProbe>;
    Octets input;
    Octets &
    in() noexcept {
        return input;
    }
};
class UnsizedEndLine : public qb::protocol::base::byte_terminated<CustomProbe<unsized_end_octets>, '\n'> {
public:
    using byte_terminated::byte_terminated;
    void
    onMessage(std::size_t) noexcept final {}
};
struct LineFeed {
    static constexpr char _EndBytes[] = "\r\n";
};
class UnsignedDistanceLine : public qb::protocol::base::bytes_terminated<CustomProbe<unsigned_distance_octets>, LineFeed> {
public:
    using bytes_terminated::bytes_terminated;
    void
    onMessage(std::size_t) noexcept final {}
};

// `Framer` has looked at `held` octets that hold no message; the input is emptied under it, as a `close()` made in a
// handler empties it, and `next` comes. What it answers for the empty input, then for `next`, `size` octets of a message.
template <typename Framer>
void
frames_an_input_emptied_under_it(std::string_view next, std::size_t size) {
    for (const std::size_t held : {std::size_t{16}, std::size_t{17}, std::size_t{40}, std::size_t{200}, std::size_t{70000}}) {
        ProtocolProbe probe;
        Framer        framer{probe};
        probe.append(std::string(held, 'x'));
        ASSERT_EQ(framer.getMessageSize(), 0u);
        probe.in().reset();
        ASSERT_EQ(framer.getMessageSize(), 0u) << "a message in an input emptied of " << held << " octets";
        probe.append(next);
        ASSERT_EQ(framer.getMessageSize(), size) << "past an input emptied of " << held << " octets";

        // Emptied and filled again between two searches.
        probe.in().reset();
        probe.append(std::string(held, 'x'));
        ASSERT_EQ(framer.getMessageSize(), 0u);
        probe.in().reset();
        probe.append(next.substr(0, 2));
        ASSERT_EQ(framer.getMessageSize(), 0u) << "past an input emptied of " << held << " octets, the message cut";
        probe.append(next.substr(2));
        ASSERT_EQ(framer.getMessageSize(), size);
    }
}

} // namespace

/**
 * @test A delimiter is searched in what the input holds, an input emptied since the last search included.
 * @brief Huly QB-1381. The search resumes after the octets it has looked at. An input that holds fewer was emptied since --
 *        a handler closed its transport -- and is searched from its beginning: no octet past what it holds is read.
 */
TEST(ProtocolBaseFraming, ADelimiterIsSearchedInWhatAnInputEmptiedUnderItsProtocolHolds) {
    ASSERT_NO_FATAL_FAILURE(frames_an_input_emptied_under_it<LineTerminatedProtocol>("abc\n", 4u));
    ASSERT_NO_FATAL_FAILURE(frames_an_input_emptied_under_it<HeaderTerminatedProtocol>("a\r\n\r\n", 5u));

    SizedProbe        probe;
    SizedLine         line{probe};
    const std::string held(40, 'x');
    probe.in() = held;
    ASSERT_EQ(line.getMessageSize(), 0u);
    probe.in() = {};
    ASSERT_EQ(line.getMessageSize(), 0u);
    probe.in() = held;
    ASSERT_EQ(line.getMessageSize(), 0u);
    probe.in() = "abc\n";
    EXPECT_EQ(line.getMessageSize(), 4u);
}

/**
 * @test The same over a buffer that tells what it holds by `size()` alone, its end only compared with.
 */
TEST(ProtocolBaseFraming, ABufferEmptiedUnderItsProtocolTellsItByItsSizeWhereItsEndIsNotSubtracted) {
    CustomProbe<unsized_end_octets> probe;
    UnsizedEndLine                  line{probe};
    probe.in().assign(std::string(40, 'x'));
    ASSERT_EQ(line.getMessageSize(), 0u);
    probe.in().assign("abc\n");
    EXPECT_EQ(line.getMessageSize(), 4u) << "the search went on after the octets of the message before";
    probe.in().assign(std::string(40, 'x'));
    ASSERT_EQ(line.getMessageSize(), 0u);
    probe.in().assign(std::string(40, 'x') + "\n");
    EXPECT_EQ(line.getMessageSize(), 41u);
}

/**
 * @test The same over a buffer whose positions are an unsigned distance apart: fewer octets than were looked at is not a
 *       great many.
 */
TEST(ProtocolBaseFraming, ABufferEmptiedUnderItsProtocolTellsItByADistanceThatIsUnsigned) {
    CustomProbe<unsigned_distance_octets> probe;
    UnsignedDistanceLine                  line{probe};
    probe.in().assign(std::string(40, 'x'));
    ASSERT_EQ(line.getMessageSize(), 0u);
    probe.in().assign("\r\n");
    EXPECT_EQ(line.getMessageSize(), 2u) << "the search went on after the octets of the message before";
    probe.in().assign(std::string(40, 'x'));
    ASSERT_EQ(line.getMessageSize(), 0u);
    probe.in().assign(std::string(40, 'x') + "\r\n");
    EXPECT_EQ(line.getMessageSize(), 42u);
}
