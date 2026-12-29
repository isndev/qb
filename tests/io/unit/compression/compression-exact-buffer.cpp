/**
 * @file unit/compression/compression-exact-buffer.cpp
 * @brief Streams that end exactly at the end of their output buffer (Huly QB-1464).
 *
 * zlib tells the end of a stream by a return code, and versions differ on one case: a raw deflate whose last byte is
 * the last byte of the output buffer returns Z_STREAM_END since 1.4, and Z_OK before it, the next call then writing
 * nothing and returning Z_STREAM_END. qb reads that code in the one-shot loops (deflate_into, inflate_into) and in the
 * gzip / deflate providers. The buffers here are exactly as long as the stream, one byte shorter and one byte longer.
 *
 * Both answers are given to the one-shot loop whatever zlib this is linked with: this file replaces the deflate() that
 * qb/io/compression.h calls with ending_deflate() below, which can turn one answer into the other.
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

#include <gtest/gtest.h>
#include <zlib.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

// What a call that completes the stream with its last byte of room answers.
enum class exact_end {
    of_the_library, // what the zlib linked answers
    ends,           // Z_STREAM_END, as zlib 1.4 does for a raw stream
    one_more_call   // Z_OK, the next call writing nothing and answering Z_STREAM_END
};

struct ending {
    exact_end answer = exact_end::of_the_library;
    int       calls  = 0; // calls of deflate()
    int       ended  = 0; // calls that filled their window and answered Z_STREAM_END
    int       held   = 0; // calls that filled their window with the end of the stream and answered Z_OK
};
ending g_ending;

// Whether the stream is complete: a copy of it, given room, writes nothing and ends.
bool
complete(z_stream &stream) {
    z_stream copy;
    if (deflateCopy(&copy, &stream) != Z_OK) {
        ADD_FAILURE() << "deflateCopy failed";
        return false;
    }
    Bytef room[64];
    copy.next_out    = room;
    copy.avail_out   = sizeof room;
    const int  ret   = ::deflate(&copy, Z_FINISH);
    const bool ended = ret == Z_STREAM_END && copy.avail_out == sizeof room;
    (void) deflateEnd(&copy);
    return ended;
}

int
ending_deflate(z_streamp stream, int flush) {
    const uInt room = stream->avail_out;
    int        ret  = ::deflate(stream, flush);
    ++g_ending.calls;
    if (flush != Z_FINISH || stream->avail_out != 0 || room == 0)
        return ret;
    if (ret != Z_STREAM_END && !(ret == Z_OK && complete(*stream)))
        return ret; // more is to come
    if (g_ending.answer != exact_end::of_the_library)
        ret = g_ending.answer == exact_end::ends ? Z_STREAM_END : Z_OK;
    ++(ret == Z_STREAM_END ? g_ending.ended : g_ending.held);
    return ret;
}

} // namespace

// Function-like: qb::compression::deflate, a namespace, keeps its name. Every instantiation of deflate_into in this file
// takes a growth of this file, so none is shared with the library's own.
#define deflate(stream, flush) ending_deflate(stream, flush)
#include <qb/io/compression.h>
#undef deflate

namespace {

namespace detail  = qb::compression::detail;
namespace builtin = qb::compression::builtin;
using qb::compression::operation_hint;

struct format {
    const char *name;
    int         window_bits;
};
constexpr format formats[] = {{"raw", -15}, {"zlib", 15}, {"gzip", 15 + 16}};

// Bytes that do not compress, bytes that do, and a run: stored, dynamic and fixed blocks.
std::vector<std::string>
bodies() {
    std::vector<std::string> all;
    std::string              noise(200, '\0');
    std::uint32_t            state = 0x9E3779B9u;
    for (char &c : noise) {
        state = state * 1664525u + 1013904223u;
        c     = static_cast<char>(state >> 24);
    }
    std::string text;
    for (int i = 0; i < 25; ++i)
        text += "actor " + std::to_string(i * 7919 % 1000) + " pushes an event; ";
    all.push_back(std::string{});
    all.push_back(std::string("q"));
    all.push_back(noise);
    all.push_back(text);
    all.push_back(std::string(3000, 'z'));
    return all;
}

// The growth of the one-shot helpers into a string.
struct string_growth {
    std::string &out;
    int         &windows;
    Bytef *
    operator()(std::size_t produced, std::size_t window) const {
        ++windows;
        if (out.size() < produced + window)
            out.resize(produced + window);
        return reinterpret_cast<Bytef *>(&out[0] + produced);
    }
};

std::string
one_shot_deflate(const std::string &body, int level, int window_bits, std::size_t window, int &windows) {
    std::string out;
    windows = 0;
    out.resize(detail::deflate_into(body.data(), body.size(), level, window_bits, string_growth{out, windows}, window));
    return out;
}

std::string
one_shot_inflate(const std::string &packed, int window_bits, std::size_t window, int &windows) {
    std::string out;
    windows = 0;
    out.resize(detail::inflate_into(packed.data(), packed.size(), 0, window_bits, string_growth{out, windows}, window));
    return out;
}

// One call of a provider: what it wrote, what it took, and whether it is done.
struct step {
    std::string out;
    std::size_t taken = 0;
    bool        done  = false;
};

step
compress_step(qb::compression::compress_provider &c, const std::string &in, std::size_t at, std::size_t room, operation_hint hint) {
    step        s;
    std::string window(room + 1, '\x5A'); // a byte past the room, which stays as it is
    const auto  made = c.compress(reinterpret_cast<const std::uint8_t *>(in.data()) + at, in.size() - at,
                                  reinterpret_cast<std::uint8_t *>(&window[0]), room, hint, s.taken, s.done);
    EXPECT_LE(made, room);
    EXPECT_EQ(window[room], '\x5A') << "a byte past the output buffer was written";
    s.out.assign(window.data(), made);
    return s;
}

step
decompress_step(qb::compression::decompress_provider &d, const std::string &in, std::size_t at, std::size_t room, operation_hint hint) {
    step        s;
    std::string window(room + 1, '\x5A');
    const auto  made = d.decompress(reinterpret_cast<const std::uint8_t *>(in.data()) + at, in.size() - at,
                                    reinterpret_cast<std::uint8_t *>(&window[0]), room, hint, s.taken, s.done);
    EXPECT_LE(made, room);
    EXPECT_EQ(window[room], '\x5A') << "a byte past the output buffer was written";
    s.out.assign(window.data(), made);
    return s;
}

const char *const providers[] = {builtin::algorithm::GZIP, builtin::algorithm::DEFLATE};

std::string
provider_pack(qb::compression::compress_provider &c, const std::string &body) {
    const step s = compress_step(c, body, 0, body.size() + 256, operation_hint::is_last);
    EXPECT_TRUE(s.done);
    EXPECT_EQ(s.taken, body.size());
    return s.out;
}

} // namespace

// The one-shot loop with windows exactly as long as the stream, one byte shorter and one byte longer, for the three
// formats and both answers to an exact end: the same stream each time, and zlib reads the body back from it.
TEST(CompressionExactBuffer, OneShotDeflateIsTheSameStreamWhateverTheEndAnswers) {
    for (const format &f : formats)
        for (const std::string &body : bodies())
            for (const int level : {Z_NO_COMPRESSION, Z_BEST_SPEED, Z_DEFAULT_COMPRESSION}) {
                g_ending                  = {};
                int               windows = 0;
                const std::string packed  = one_shot_deflate(body, level, f.window_bits, detail::zlib_max_chunk, windows);
                ASSERT_FALSE(packed.empty());
                for (const std::size_t window : {packed.size() - 1, packed.size(), packed.size() + 1})
                    for (const exact_end answer : {exact_end::of_the_library, exact_end::ends, exact_end::one_more_call}) {
                        SCOPED_TRACE(::testing::Message() << f.name << ", " << body.size() << " bytes, level " << level << ", window " << window
                                                          << " of " << packed.size() << ", answer " << static_cast<int>(answer));
                        g_ending                = {answer};
                        const std::string again = one_shot_deflate(body, level, f.window_bits, (std::max) (window, std::size_t{1}), windows);
                        EXPECT_EQ(windows, g_ending.calls);
                        if (level != Z_NO_COMPRESSION) { // stored blocks are cut to the room they are given
                            EXPECT_TRUE(again == packed) << again.size() << " bytes";
                        }
                        std::string back;
                        ASSERT_NO_THROW((void) qb::compression::uncompress(back, again.data(), again.size(), 0, f.window_bits));
                        EXPECT_TRUE(back == body) << back.size() << " bytes came back";
                    }
            }
}

// The exact end is reached, and each answer is given: a call that fills its window with the end of the stream ends the
// loop at once, or is followed by one more call, which writes nothing.
TEST(CompressionExactBuffer, OneShotDeflateReachesAnExactEndWithEitherAnswer) {
    const std::string body = bodies()[2]; // shorter than its stream: one call takes it whole
    for (const format &f : formats) {
        SCOPED_TRACE(f.name);
        g_ending                  = {};
        int               windows = 0;
        const std::string packed  = one_shot_deflate(body, Z_DEFAULT_COMPRESSION, f.window_bits, detail::zlib_max_chunk, windows);
        ASSERT_GT(packed.size(), body.size());

        g_ending = {exact_end::ends};
        EXPECT_TRUE(one_shot_deflate(body, Z_DEFAULT_COMPRESSION, f.window_bits, packed.size(), windows) == packed);
        EXPECT_EQ(g_ending.ended, 1);
        EXPECT_EQ(g_ending.held, 0);
        EXPECT_EQ(windows, 1);

        g_ending = {exact_end::one_more_call};
        EXPECT_TRUE(one_shot_deflate(body, Z_DEFAULT_COMPRESSION, f.window_bits, packed.size(), windows) == packed);
        EXPECT_EQ(g_ending.ended, 0);
        EXPECT_EQ(g_ending.held, 1);
        EXPECT_EQ(windows, 2);

        // The zlib linked gives one of the two.
        g_ending = {};
        EXPECT_TRUE(one_shot_deflate(body, Z_DEFAULT_COMPRESSION, f.window_bits, packed.size(), windows) == packed);
        EXPECT_EQ(g_ending.ended + g_ending.held, 1);
        EXPECT_EQ(windows, 1 + g_ending.held);
        RecordProperty(std::string("exact_end_") + f.name, g_ending.ended ? "Z_STREAM_END" : "Z_OK");
        RecordProperty("zlib", zlibVersion());
        RecordProperty("zlib_header", ZLIB_VERSION);
    }
}

// Every window from one byte to the whole stream and one more, so that the end of the stream falls on each place of a
// window, its trailer included.
TEST(CompressionExactBuffer, OneShotDeflateIsTheSameStreamThroughEveryWindow) {
    for (const format &f : formats)
        for (const std::string &body : bodies()) {
            g_ending                  = {};
            int               windows = 0;
            const std::string packed  = one_shot_deflate(body, Z_DEFAULT_COMPRESSION, f.window_bits, detail::zlib_max_chunk, windows);
            int               ended = 0, held = 0;
            for (const exact_end answer : {exact_end::ends, exact_end::one_more_call})
                for (std::size_t window = 1; window <= packed.size() + 1; ++window) {
                    g_ending = {answer};
                    ASSERT_TRUE(one_shot_deflate(body, Z_DEFAULT_COMPRESSION, f.window_bits, window, windows) == packed)
                        << f.name << ", " << body.size() << " bytes, window " << window << ", answer " << static_cast<int>(answer);
                    ended += g_ending.ended;
                    held += g_ending.held;
                }
            EXPECT_GT(ended, 0) << f.name << ", " << body.size() << " bytes";
            EXPECT_GT(held, 0) << f.name << ", " << body.size() << " bytes";
        }
}

// The one-shot inflate through every window from one byte to the whole body and one more: the last byte of the body falls
// on the last of a window, and on each other place of it.
TEST(CompressionExactBuffer, OneShotInflateGivesTheBodyThroughEveryWindow) {
    g_ending = {};
    for (const format &f : formats)
        for (const std::string &body : bodies()) {
            int               windows = 0;
            const std::string packed  = one_shot_deflate(body, Z_DEFAULT_COMPRESSION, f.window_bits, detail::zlib_max_chunk, windows);
            const std::string cut     = packed.substr(0, packed.size() - 1); // it has no end, whatever the window
            for (std::size_t window = 1; window <= body.size() + 1; ++window) {
                SCOPED_TRACE(::testing::Message() << f.name << ", window " << window << " of " << body.size());
                std::string back;
                ASSERT_NO_THROW(back = one_shot_inflate(packed, f.window_bits, window, windows));
                ASSERT_TRUE(back == body) << back.size() << " bytes came back";
                ASSERT_THROW((void) one_shot_inflate(cut, f.window_bits, window, windows), std::runtime_error);
            }
        }
}

// The pipe one-shots append the same bytes, and leave nothing of the room they took beyond them.
TEST(CompressionExactBuffer, ThePipeOneShotsHoldTheStreamAndNothingMore) {
    g_ending = {};
    for (const format &f : formats)
        for (const std::string &body : bodies()) {
            SCOPED_TRACE(::testing::Message() << f.name << ", " << body.size() << " bytes");
            int                       windows = 0;
            const std::string         packed  = one_shot_deflate(body, Z_DEFAULT_COMPRESSION, f.window_bits, detail::zlib_max_chunk, windows);
            qb::allocator::pipe<char> out;
            out.put("kept", 4);
            EXPECT_EQ(qb::compression::compress(out, body.data(), body.size(), Z_DEFAULT_COMPRESSION, f.window_bits), packed.size());
            EXPECT_EQ(out.str(), "kept" + packed);
            qb::allocator::pipe<char> back;
            back.put("kept", 4);
            EXPECT_EQ(qb::compression::uncompress(back, packed.data(), packed.size(), 0, f.window_bits), body.size());
            EXPECT_EQ(back.str(), "kept" + body);
        }
}

// The providers, the output buffer cut `left` bytes before the end of the stream, then given those bytes exactly: the
// stream is the one a roomy buffer gets, `done` comes with its last byte or with one more call that writes nothing, and
// never before it. The cuts pass over the trailer (zlib 4 bytes, gzip 8) and the end of the last block.
TEST(CompressionExactBuffer, AProviderIsDoneWithTheLastByteAndNotBefore) {
    for (const char *name : providers)
        for (const std::string &body : bodies()) {
            const std::string packed = provider_pack(*builtin::make_compressor(name), body);
            for (std::size_t left = 0; left <= (std::min) (packed.size() - 1, std::size_t{20}); ++left) {
                SCOPED_TRACE(::testing::Message() << name << ", " << body.size() << " bytes, cut " << left << " before the end");
                auto        c   = builtin::make_compressor(name);
                step        s   = compress_step(*c, body, 0, packed.size() - left, operation_hint::is_last);
                std::size_t at  = s.taken;
                std::string out = s.out;
                EXPECT_EQ(s.done, left == 0) << out.size() << " of " << packed.size() << " bytes";
                for (int calls = 0; !s.done; ++calls) {
                    ASSERT_LT(calls, 64) << "the stream never ends";
                    const std::size_t missing = packed.size() - out.size();
                    s                         = compress_step(*c, body, at, (std::max) (missing, std::size_t{1}), operation_hint::is_last);
                    at += s.taken;
                    out += s.out;
                    if (missing == 0) {
                        EXPECT_TRUE(s.done && s.out.empty()) << "one more call ends the stream and writes nothing";
                    }
                    if (s.done) {
                        EXPECT_EQ(out.size(), packed.size());
                    }
                }
                EXPECT_TRUE(out == packed);
                // A finished stream answers at once, with nothing.
                const step after = compress_step(*c, body, 0, 16, operation_hint::is_last);
                EXPECT_TRUE(after.done && after.out.empty() && after.taken == 0);
            }
            const step roomy = compress_step(*builtin::make_compressor(name), body, 0, packed.size() + 1, operation_hint::is_last);
            EXPECT_TRUE(roomy.done && roomy.out == packed);
        }
}

// The providers' other direction: an output buffer exactly as long as the body ends the stream in one call.
TEST(CompressionExactBuffer, AProviderInflatesIntoAnExactBuffer) {
    for (const char *name : providers)
        for (const std::string &body : bodies()) {
            const std::string packed = provider_pack(*builtin::make_compressor(name), body);
            SCOPED_TRACE(::testing::Message() << name << ", " << body.size() << " bytes");
            if (!body.empty()) {
                const step exact = decompress_step(*builtin::make_decompressor(name), packed, 0, body.size(), operation_hint::is_last);
                EXPECT_TRUE(exact.done);
                EXPECT_EQ(exact.taken, packed.size());
                EXPECT_TRUE(exact.out == body);
            }
            const step roomy = decompress_step(*builtin::make_decompressor(name), packed, 0, body.size() + 1, operation_hint::is_last);
            EXPECT_TRUE(roomy.done && roomy.out == body);
            if (body.size() < 2)
                continue;
            auto d     = builtin::make_decompressor(name);
            step first = decompress_step(*d, packed, 0, body.size() - 1, operation_hint::is_last);
            EXPECT_FALSE(first.done);
            EXPECT_TRUE(first.out == body.substr(0, body.size() - 1));
            const step last = decompress_step(*d, packed, first.taken, 1, operation_hint::is_last);
            EXPECT_TRUE(last.done);
            EXPECT_TRUE(last.out == body.substr(body.size() - 1));
        }
}

// Flushes that fill their buffer exactly: the calls without `is_last` never end the stream, and what they gave, with
// what the last call gives, is the body.
TEST(CompressionExactBuffer, AFlushThatFillsItsBufferDoesNotEndTheStream) {
    const std::string body = bodies()[3];
    for (const char *name : providers) {
        const step whole = compress_step(*builtin::make_compressor(name), body, 0, body.size() + 256, operation_hint::has_more);
        ASSERT_FALSE(whole.done);
        ASSERT_EQ(whole.taken, body.size());
        for (const std::size_t room : {whole.out.size() - 1, whole.out.size(), whole.out.size() + 1}) {
            SCOPED_TRACE(::testing::Message() << name << ", " << room << " of " << whole.out.size());
            auto        c   = builtin::make_compressor(name);
            step        s   = compress_step(*c, body, 0, room, operation_hint::has_more);
            std::string out = s.out;
            EXPECT_FALSE(s.done);
            for (int calls = 0; !s.out.empty() || s.taken != 0; ++calls) { // until a call has nothing more to give
                ASSERT_LT(calls, 64) << "the flush never ends";
                s = compress_step(*c, body, body.size(), 64, operation_hint::has_more);
                out += s.out;
                EXPECT_FALSE(s.done);
            }
            s = compress_step(*c, body, body.size(), 64, operation_hint::is_last);
            out += s.out;
            EXPECT_TRUE(s.done);
            const step back = decompress_step(*builtin::make_decompressor(name), out, 0, body.size(), operation_hint::is_last);
            EXPECT_TRUE(back.done);
            EXPECT_TRUE(back.out == body);
        }
    }
}

// A compressor reused after reset() -- its stream finished, cut in the middle of its end, or flushed only -- writes the
// stream a new one writes, header included. zlib 1.4 forgets at a reset the gzip header a caller set (deflateSetHeader);
// qb sets none, so the header is zlib's own before and after.
TEST(CompressionExactBuffer, AResetCompressorWritesWhatANewOneWrites) {
    const std::vector<std::string> all = bodies();
    for (const char *name : providers)
        for (const std::string &body : all) {
            SCOPED_TRACE(::testing::Message() << name << ", " << body.size() << " bytes");
            const std::string packed = provider_pack(*builtin::make_compressor(name), body);
            auto              c      = builtin::make_compressor(name);
            EXPECT_TRUE(provider_pack(*c, all[3]).size() > 0);
            c->reset();
            EXPECT_TRUE(provider_pack(*c, body) == packed) << "after a finished stream";
            c->reset();
            EXPECT_TRUE(provider_pack(*c, body) == packed) << "after the same stream";
            c->reset();
            EXPECT_FALSE(compress_step(*c, all[2], 0, 100, operation_hint::is_last).done);
            c->reset();
            EXPECT_TRUE(provider_pack(*c, body) == packed) << "after a stream cut before its end";
            c->reset();
            EXPECT_FALSE(compress_step(*c, all[3], 0, 16, operation_hint::has_more).done);
            c->reset();
            EXPECT_TRUE(provider_pack(*c, body) == packed) << "after a flush cut by its buffer";
        }
    // The ten bytes of a gzip header no one filled: magic, deflate, no flag, no time; the last two tell the level and the
    // system zlib was built for.
    auto gzip = builtin::make_compressor(builtin::algorithm::GZIP);
    for (int stream = 0; stream < 2; ++stream) {
        const std::string packed = provider_pack(*gzip, all[3]);
        ASSERT_GT(packed.size(), 18u);
        EXPECT_EQ(packed.substr(0, 8), std::string("\x1f\x8b\x08\0\0\0\0\0", 8)) << "stream " << stream;
        gzip->reset();
    }
}

// A decompressor reused after reset() reads the next stream, whatever it was doing: at its end, in the middle of a
// stream, or after bytes that are no stream.
TEST(CompressionExactBuffer, AResetDecompressorReadsTheNextStream) {
    const std::vector<std::string> all = bodies();
    for (const char *name : providers) {
        const std::string text  = provider_pack(*builtin::make_compressor(name), all[3]);
        const std::string noise = provider_pack(*builtin::make_compressor(name), all[2]);
        auto              d     = builtin::make_decompressor(name);
        const auto        reads = [&](const std::string &packed, const std::string &body) {
            const step s = decompress_step(*d, packed, 0, body.size(), operation_hint::is_last);
            return s.done && s.out == body;
        };
        SCOPED_TRACE(name);
        EXPECT_TRUE(reads(text, all[3]));
        d->reset();
        EXPECT_TRUE(reads(noise, all[2])) << "after a finished stream";
        d->reset();
        EXPECT_FALSE(decompress_step(*d, text, 0, 10, operation_hint::is_last).done);
        d->reset();
        EXPECT_TRUE(reads(noise, all[2])) << "after a stream left in its middle";
        d->reset();
        EXPECT_THROW((void) decompress_step(*d, "not a compressed stream", 0, 64, operation_hint::is_last), std::runtime_error);
        d->reset();
        EXPECT_TRUE(reads(text, all[3])) << "after bytes that are no stream";
    }
}
