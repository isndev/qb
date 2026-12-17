/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/core/uuid-codec.cpp
 * @brief `qb::uuid` text and name codecs -- the stream inserter and to_string, the SHA-1 behind UUIDv5.
 *
 * `qb::uuid` is the vendored stduuid fork (qb/vendor/uuid/include/uuid.h). Two of its codecs are pinned here, both
 * pure arithmetic: NO engine, NO socket, NO event loop.
 *
 *  - The TEXT codec. `operator<<` writes the canonical 36-character form whatever the stream's formatting state, and
 *    leaves that state as it found it except for width(), which pads the whole text as for any formatted inserter
 *    (Huly QB-382). It used to force hex / fill '0' / width 2 per byte and keep the caller's adjustfield and showbase:
 *    on a `std::left` stream the byte 0x04 came out as "40" -- another identifier -- and the fill '0' stayed behind.
 *    The oracle is the identity: the text parses back to the same uuid.
 *  - The NAME codec. UUIDv5 hashes namespace + name with the fork's SHA-1, whose padding wrote the low 32 bits of the
 *    64-bit message bit length and four zero bytes for the high ones (Huly QB-383): from 2^29 bytes hashed (512 MiB,
 *    namespace included) the digest was not SHA-1's. Known answers come from FIPS 180 and RFC 9562 / Python's
 *    hashlib and uuid modules, an implementation independent of this one.
 *  - The HASH. `std::hash<uuid>` reads the 16 bytes: noexcept, no allocation (counted by the global allocation
 *    functions this binary replaces, tests/shared/qb_test_global_allocation.h), equal ids equal, and ids that count
 *    upwards or differ in one half only spread over both table families' slots (Huly QB-1284).
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <ios>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <qb/system/container/unordered_map.h>
#include <qb/uuid.h>

#include "qb_test_global_allocation.h" // the twenty global allocation forms, replaced: admit() below counts each

// This binary's allocations, counted: what a hash of a uuid allocates is read as the count's difference.
namespace uuid_codec_alloc {
std::atomic<std::size_t> made{0};
} // namespace uuid_codec_alloc

bool
qb::test::global_allocation::admit(std::size_t) noexcept {
    uuid_codec_alloc::made.fetch_add(1, std::memory_order_relaxed);
    return true;
}

namespace uuid_codec_test {

// Bytes chosen so that a per-byte formatting mistake shows: a lone high nibble (0x40), a lone low one (0x04, 0x0a),
// zeros (no showbase prefix is printed for 0), and 0xff.
const uuids::uuid probe{{0x04, 0x0a, 0x00, 0xff, 0x10, 0x20, 0x40, 0x01, 0x80, 0x02, 0x00, 0x11, 0x22, 0x33, 0x44, 0x55}};
constexpr char    canonical[] = "040a00ff-1020-4001-8002-001122334455";

std::string
hex_digest(uuids::detail::sha1 &hasher) {
    uuids::detail::sha1::digest8_t digest;
    hasher.get_digest_bytes(digest);
    std::string hex;
    for (const std::uint8_t byte : digest) {
        hex += "0123456789abcdef"[byte >> 4];
        hex += "0123456789abcdef"[byte & 0xF];
    }
    return hex;
}

std::string
sha1_of(std::string const &message) {
    uuids::detail::sha1 hasher;
    hasher.process_bytes(message.data(), message.size());
    return hex_digest(hasher);
}

uuids::uuid
parsed(std::string const &text) {
    const auto id = uuids::uuid::from_string(text);
    return id ? *id : uuids::uuid{};
}

} // namespace uuid_codec_test

// =============================================================================
// TEXT: operator<< and to_string (Huly QB-382)
// =============================================================================

/**
 * @test Whatever adjustfield, basefield, showbase or fill the stream holds, the uuid comes out canonical.
 * @brief The text is the identifier: it must parse back to the same uuid. Before Huly QB-382 `std::left` turned 0x04
 *        into "40", and showbase prefixed the non-zero bytes with "0x".
 */
TEST(UuidText, TheStreamFormatNeverChangesTheIdentifierWritten) {
    using uuid_codec_test::canonical;
    using uuid_codec_test::probe;

    struct Format {
        const char *name;
        void (*apply)(std::ostream &);
    };
    const Format formats[] = {
        {"default", [](std::ostream &) {}},
        {"left", [](std::ostream &os) { os << std::left; }},
        {"right", [](std::ostream &os) { os << std::right; }},
        {"internal", [](std::ostream &os) { os << std::internal; }},
        {"showbase", [](std::ostream &os) { os << std::showbase; }},
        {"internal+showbase", [](std::ostream &os) { os << std::internal << std::showbase; }},
        {"left+fill*", [](std::ostream &os) { os << std::left << std::setfill('*'); }},
        {"dec", [](std::ostream &os) { os << std::dec; }},
        {"oct+showbase", [](std::ostream &os) { os << std::oct << std::showbase; }},
        {"showpos", [](std::ostream &os) { os << std::showpos; }},
    };
    for (const Format &f : formats) {
        std::ostringstream os;
        f.apply(os);
        os << probe;
        EXPECT_EQ(os.str(), canonical) << f.name << ": the stream's formatting state changed the text";
        EXPECT_EQ(uuid_codec_test::parsed(os.str()), probe) << f.name << ": the text names another identifier";
    }

    // Upper-case hexadecimal is the same identifier, and is honoured.
    std::ostringstream upper;
    upper << std::uppercase << probe;
    EXPECT_EQ(upper.str(), "040A00FF-1020-4001-8002-001122334455");
    EXPECT_EQ(uuid_codec_test::parsed(upper.str()), probe);

    // A wide stream writes the same characters.
    std::wostringstream wide;
    wide << std::left << std::showbase << probe;
    EXPECT_EQ(wide.str(), std::wstring(std::begin(canonical), std::end(canonical) - 1));

    // to_string builds the canonical text, whatever any stream's state.
    EXPECT_EQ(uuids::to_string(probe), canonical);
    EXPECT_EQ(uuids::to_string<wchar_t>(probe), std::wstring(std::begin(canonical), std::end(canonical) - 1));
}

/**
 * @test The insertion leaves the stream's flags and fill as it found them, and pads the WHOLE text to width().
 * @brief Before Huly QB-382 the fill stayed '0' (the next padded value printed "007"), and the caller's width was
 *        replaced by the first byte's setw(2). A uuid now behaves as any formatted inserter (a std::string):
 *        width() pads the 36 characters with the caller's fill on the caller's side, then width() is 0.
 */
TEST(UuidText, TheInsertionLeavesTheStreamStateAndPadsTheWholeText) {
    using uuid_codec_test::canonical;
    using uuid_codec_test::probe;

    std::ostringstream os;
    os << std::hex << std::showbase;
    const auto flags = os.flags();
    const auto fill  = os.fill();
    os << probe;
    EXPECT_EQ(os.flags(), flags) << "the flags were not restored";
    EXPECT_EQ(os.fill(), fill) << "the fill the inserter used stayed behind";
    EXPECT_EQ(os.width(), 0);
    os << std::dec << std::noshowbase << '|' << std::setw(3) << 7;
    EXPECT_EQ(os.str(), std::string(canonical) + "|  7") << "the next padded value saw the inserter's fill";

    std::ostringstream right;
    right << std::setfill('.') << std::setw(40) << probe << '|';
    EXPECT_EQ(right.str(), std::string("....") + canonical + "|") << "width() must pad the whole identifier";
    EXPECT_EQ(right.width(), 0);
    std::ostringstream left;
    left << std::left << std::setw(38) << probe << '|';
    EXPECT_EQ(left.str(), std::string(canonical) + "  |");
}

// =============================================================================
// NAME: the SHA-1 behind UUIDv5 (Huly QB-383)
// =============================================================================

/**
 * @test The fork's SHA-1 gives FIPS 180's known answers, across one, two and many blocks.
 */
TEST(UuidName, Sha1MatchesTheKnownAnswers) {
    using uuid_codec_test::sha1_of;
    EXPECT_EQ(sha1_of(""), "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    EXPECT_EQ(sha1_of("abc"), "a9993e364706816aba3e25717850c26c9cd0d89d");
    // 56 bytes: the length no longer fits the first block's tail, the padding takes a second one.
    EXPECT_EQ(sha1_of("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"), "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    EXPECT_EQ(sha1_of(std::string(1000000, 'a')), "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
}

/**
 * @test UUIDv5 of a name in a standard namespace is RFC 9562's: version 5, variant 10, the SHA-1 prefix.
 */
TEST(UuidName, Version5MatchesTheReferenceImplementation) {
    uuids::uuid_name_generator dns(uuids::uuid_namespace_dns);
    const uuids::uuid          id = dns("www.example.com");
    EXPECT_EQ(uuids::to_string(id), "2ed6657d-e927-568b-95e1-2665a8aea6a2");
    EXPECT_EQ(id.version(), uuids::uuid_version::name_based_sha1);
    EXPECT_EQ(id.variant(), uuids::uuid_variant::rfc);
    uuids::uuid_name_generator url(uuids::uuid_namespace_url);
    EXPECT_EQ(uuids::to_string(url(std::string("https://cpp.actor/"))), "9e224310-dcbd-5f79-bf35-88576ab1a52c");
    EXPECT_EQ(dns("www.example.com"), id) << "a name generator is a function of the name";
}

#if defined(NDEBUG)
/**
 * @test SHA-1 encodes the message length on 64 bits: from 2^29 bytes the high word of the bit count is no longer 0.
 * @brief Huly QB-383: the padding wrote four zero bytes, then the LOW 32 bits of the bit count. 2^29 bytes are
 *        2^32 bits: the encoded length wrapped to 0 and the digest was another message's. A UUIDv5 reaches it once
 *        namespace (16 bytes) plus name reach 512 MiB. The message is streamed from one zeroed MiB -- no 512 MiB
 *        allocation -- and checked against hashlib on both sides of the boundary.
 *
 *        Optimised builds only: half a gigabyte through the byte-wise compression takes about a second at -O3 and
 *        tens of seconds at -O0 under a sanitizer, which adds nothing to arithmetic on a counter. The release
 *        suites run it; the known answers above run everywhere.
 */
TEST(UuidName, Sha1EncodesTheWholeBitLengthFrom512MiB) {
    const std::vector<std::uint8_t> zeros(std::size_t{1} << 20, 0);

    uuids::detail::sha1 below;
    for (int i = 0; i < 511; ++i)
        below.process_bytes(zeros.data(), zeros.size());
    below.process_bytes(zeros.data(), zeros.size() - 1);
    EXPECT_EQ(uuid_codec_test::hex_digest(below), "7d32aa572655d797397393e83c8204082f7e71e5") << "2^29 - 1 bytes";

    uuids::detail::sha1 at;
    for (int i = 0; i < 512; ++i)
        at.process_bytes(zeros.data(), zeros.size());
    EXPECT_EQ(uuid_codec_test::hex_digest(at), "5b088492c9f4778f409b7ae61477dec124c99033")
        << "2^29 bytes = 2^32 bits: the high 32 bits of the bit length were written as 0";
}
#endif

// =============================================================================

namespace uuid_codec_test {

/// `count` ids from `base`, one step apart in the bytes [`from`, `to`), the last of them the lowest: an id that counts
/// upwards in its last bytes, or in one half only; `alike`: the same count written in the other half too (a hash that
/// only xors the halves gives all of them one value).
std::vector<uuids::uuid>
counting(uuids::uuid const &base, std::size_t from, std::size_t to, std::size_t count, bool alike = false) {
    std::array<uuids::uuid::value_type, 16> bytes{};
    for (std::size_t i = 0; i < 16; ++i)
        bytes[i] = static_cast<uuids::uuid::value_type>(base.as_bytes()[i]);
    std::vector<uuids::uuid> ids;
    for (std::size_t n = 0; n < count; ++n) {
        if (alike)
            for (std::size_t b = from; b < to; ++b)
                bytes[b + 8] = bytes[b];
        ids.emplace_back(bytes);
        for (std::size_t b = to; b-- > from && ++bytes[b] == 0;) {
        }
    }
    return ids;
}

/// The ids that share a slot with an earlier one when `ids.size()` slots are indexed as qb's tables index them.
std::size_t
sharing_a_slot(std::vector<uuids::uuid> const &ids) {
    ska::fibonacci_hash_policy policy;
    std::size_t                slots = ids.size();
    policy.commit(policy.next_size_over(slots));
    std::vector<bool> taken(slots, false);
    std::size_t       shared = 0;
    for (auto const &id : ids) {
        const auto at = policy.index_for_hash(std::hash<uuids::uuid>{}(id), slots - 1);
        shared += taken[at] ? 1 : 0;
        taken[at] = true;
    }
    return shared;
}

} // namespace uuid_codec_test

static_assert(noexcept(std::hash<uuids::uuid>{}(std::declval<uuids::uuid const &>())), "a uuid's hash is noexcept");

/**
 * @test Equal ids hash equal: an id and its copy, and the id parsed back from its text
 */
TEST(UuidHash, EqualIdsHashEqual) {
    const auto copy   = uuid_codec_test::probe;
    const auto parsed = uuids::uuid::from_string(std::string_view{uuid_codec_test::canonical});
    EXPECT_EQ(std::hash<uuids::uuid>{}(copy), std::hash<uuids::uuid>{}(uuid_codec_test::probe));
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(std::hash<uuids::uuid>{}(*parsed), std::hash<uuids::uuid>{}(copy));
}

/**
 * @test A uuid's hash reads its bytes: a thousand hashes allocate nothing
 * @brief Huly QB-1284: the hash built the 36-character text and hashed the string -- an allocation and a formatting at
 *        every lookup, insert and erase of a table keyed by uuid (io_handler's sessions). Counted by the replaced
 *        global allocation functions (qb_test_global_allocation.h), which first see the text to_string() makes: 36
 *        characters, past any small-string buffer. Skipped where a sanitizer's runtime defines every allocation form
 *        and none can be replaced.
 */
TEST(UuidHash, AThousandHashesAllocateNothing) {
    if (!qb::test::global_allocation::replaced)
        GTEST_SKIP() << "this sanitizer's runtime defines every global allocation form: none is replaced, none counted";
    const auto shown = uuid_codec_alloc::made.load();
    EXPECT_EQ(uuids::to_string(uuid_codec_test::probe), uuid_codec_test::canonical);
    ASSERT_GT(uuid_codec_alloc::made.load(), shown) << "the count did not see the text to_string() allocates";

    std::size_t hashed = 0;
    const auto  before = uuid_codec_alloc::made.load();
    for (int i = 0; i < 1000; ++i)
        hashed += std::hash<uuids::uuid>{}(uuid_codec_test::probe);
    const auto allocated = uuid_codec_alloc::made.load() - before;
    EXPECT_EQ(allocated, 0u) << "a hash of a uuid allocated";
    EXPECT_EQ(hashed, 1000 * std::hash<uuids::uuid>{}(uuid_codec_test::probe));
}

/**
 * @test Ids that count upwards, in their last bytes, in one half only or in both alike, spread over both table families'
 *       slots
 * @brief Huly QB-1284: 65 536 ids each way from a fixed id. Indexed as qb's tables index them (their fibonacci policy) at
 *        one slot an id, the ids sharing a slot with an earlier one stay within 2 % of a random hash's 1/e of them
 *        (24 109); a qb::unordered_flat_map holding them needs no slot beyond its load factor's (2 an id) -- a probe
 *        longer than its limit would have grown it --; and a qb::unordered_map holding them chains no more than 16 ids
 *        to a slot (8 or 9 for random ids). Its bucket count says nothing of the hash: a chained table grows by its load
 *        factor alone, one slot an id whatever the hash; a hash that sends a few hundred ids to one slot keeps the shared
 *        count within 2 % and fails the chain.
 */
TEST(UuidHash, IdsThatCountUpwardsSpreadOverBothTableFamilies) {
    constexpr std::size_t count = std::size_t{1} << 16;
    const struct {
        char const *name;
        std::size_t from, to;
        bool        alike;
    } ways[] = {
        {"the last bytes", 14, 16, false},
        {"the high half's first bytes", 8, 10, false},
        {"the low half only", 0, 8, false},
        {"both halves alike", 6, 8, true}
    };
    for (auto const &way : ways) {
        const auto ids    = uuid_codec_test::counting(uuid_codec_test::probe, way.from, way.to, count, way.alike);
        const auto shared = uuid_codec_test::sharing_a_slot(ids);
        std::cout << "[  COUNT   ] " << count << " ids counting in " << way.name << ": " << shared << " share a slot\n";
        ASSERT_GT(shared, 23627u) << way.name;
        ASSERT_LT(shared, 24591u) << way.name; // the tables below are filled only by a hash that spreads
        qb::unordered_flat_map<uuids::uuid, int> flat;
        qb::unordered_map<uuids::uuid, int>      chained;
        for (auto const &id : ids) {
            flat.emplace(id, 0);
            chained.emplace(id, 0);
        }
        EXPECT_EQ(flat.size(), count);
        EXPECT_EQ(flat.bucket_count(), 2 * count) << way.name << ": the flat table grew past its load factor";
        std::vector<std::size_t> chain(chained.bucket_count(), 0); // qb::unordered_map has no bucket_size()
        std::size_t              longest = 0;
        for (auto const &id : ids)
            longest = std::max(longest, ++chain[chained.bucket(id)]);
        EXPECT_LE(longest, 16u) << way.name << ": " << longest << " ids chained to one slot";
    }
}
