/**
 * @file qb/io/compression.cpp
 * @brief Implementation of compression and decompression interfaces
 *
 * @details This file provides implementations for various compression algorithms
 * including GZIP and DEFLATE using zlib. It includes compressors, decompressors, and
 * factory classes for creating compression/decompression providers. The implementation
 * supports both streaming and one-shot compression operations.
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
 * @ingroup IO
 */

#include <qb/io/compression.h>

#include <cstring> // For std::memset
#include <functional>
#include <new> // std::launder
#include <string_view>
#include <utility> // std::forward

#if defined(QB_HAS_COMPRESSION)
#include <zlib.h>
// zconf.h may define compress
#ifdef compress
#undef compress
#endif
#endif
#if defined(QB_HAS_COMPRESSION) && defined(QB_HAS_ZSTD)
#include <zstd.h>
#endif
#if defined(QB_HAS_COMPRESSION) && defined(QB_HAS_BROTLI)
#include <brotli/decode.h>
#include <brotli/encode.h>
#endif
#define _XPLATSTR(x) x

static bool
iequals(std::string_view a, std::string_view b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](char ca, char cb) {
        // Cast to unsigned char: tolower() with a negative
        // char is UB per the C standard.
        return tolower(static_cast<unsigned char>(ca)) == tolower(static_cast<unsigned char>(cb));
    });
}

namespace qb {
namespace compression {
namespace builtin {
namespace {
/// A `T` built on first use, as a function's static, and never destroyed: the tables and the names below serve an object of
/// static storage of the program, made before `main` or ended after this library's own statics (Huly QB-1284).
template <typename T>
class kept {
    alignas(T) unsigned char _storage[sizeof(T)];

public:
    template <typename... Args>
    explicit kept(Args &&...args) {
        new (_storage) T(std::forward<Args>(args)...);
    }
    kept(kept const &)            = delete;
    kept &operator=(kept const &) = delete;

    T const &
    operator*() const noexcept {
        return *std::launder(reinterpret_cast<T const *>(_storage));
    }
};
} // namespace

#if defined(QB_HAS_COMPRESSION)
static const std::string &
gzip_name() {
    static const kept<std::string> name(algorithm::GZIP);
    return *name;
}

static const std::string &
deflate_name() {
    static const kept<std::string> name(algorithm::DEFLATE);
    return *name;
}

// A shared base class for the gzip and deflate compressors
class zlib_compressor_base : public compress_provider {
public:
    zlib_compressor_base(int windowBits, int compressionLevel = Z_DEFAULT_COMPRESSION, int method = Z_DEFLATED,
                         int strategy = Z_DEFAULT_STRATEGY, int memLevel = MAX_MEM_LEVEL)
        : m_state{Z_STREAM_ERROR} // Initialize to invalid state
        , m_algorithm(windowBits >= 16 ? gzip_name() : deflate_name())
        , m_initialized{false} {
        // Initialize the z_stream structure to zero before use
        std::memset(&m_stream, 0, sizeof(m_stream));

        m_state = deflateInit2(&m_stream, compressionLevel, method, windowBits, memLevel, strategy);
        if (m_state != Z_OK) {
            // Initialization failed - ensure we don't try to cleanup
            m_initialized = false;
            throw std::runtime_error("Failed to initialize zlib compressor: error " + std::to_string(m_state));
        }
        m_initialized = true;
    }

    const std::string &
    algorithm() const {
        return m_algorithm;
    }

    size_t
    compress(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size, operation_hint hint, size_t &input_bytes_processed,
             bool &done) {
        if (!m_initialized) {
            throw std::runtime_error("Compressor not properly initialized");
        }

        // An empty call without `is_last` has nothing to do -- unless the previous one filled its buffer before its
        // flush was complete: then deflate still holds output, and this call is how the caller drains it (Huly QB-355).
        if (m_state == Z_STREAM_END || (hint != operation_hint::is_last && !input_size && !m_flushing)) {
            input_bytes_processed = 0;
            done                  = (m_state == Z_STREAM_END);
            return 0;
        }

        if (m_state != Z_OK && m_state != Z_BUF_ERROR && m_state != Z_STREAM_ERROR) {
            throw std::runtime_error("Prior unrecoverable compression stream error " + std::to_string(m_state));
        }

        // zlib counts a call's input and output in a 32-bit uInt: it is handed what it can count, and the contract
        // reports what it took. This threw past 4 GiB (Huly QB-1004). An input cut short cannot END the stream --
        // Z_FINISH tells zlib there is no more input -- so such a call flushes as a non-final one, and the caller's
        // next call, with the rest, finishes.
        const std::size_t avail_in  = (std::min) (input_size, qb::compression::detail::zlib_max_chunk);
        const std::size_t avail_out = (std::min) (output_size, qb::compression::detail::zlib_max_chunk);
        const bool        finishing = hint == operation_hint::is_last && avail_in == input_size;
        m_stream.next_in            = const_cast<uint8_t *>(input);
        m_stream.avail_in           = static_cast<uInt>(avail_in);
        m_stream.next_out           = const_cast<uint8_t *>(output);
        m_stream.avail_out          = static_cast<uInt>(avail_out);

        m_state = ::deflate(&m_stream, finishing ? Z_FINISH : Z_PARTIAL_FLUSH);
        // Z_BUF_ERROR is "no progress was possible", never fatal: a drain call that found the flush already complete.
        if (m_state != Z_OK && m_state != Z_STREAM_ERROR && m_state != Z_BUF_ERROR && !(finishing && m_state == Z_STREAM_END)) {
            throw std::runtime_error("Unrecoverable compression stream error " + std::to_string(m_state));
        }

        // deflate's own rule: a flush that returned with the output buffer full may not be complete, and the call is
        // repeated -- with the same flush and more room -- until it leaves room unused.
        m_flushing            = !finishing && m_stream.avail_out == 0;
        input_bytes_processed = avail_in - m_stream.avail_in;
        done                  = (m_state == Z_STREAM_END);
        return avail_out - m_stream.avail_out;
    }

    void
    reset() {
        if (!m_initialized) {
            throw std::runtime_error("Compressor not properly initialized");
        }
        m_flushing = false;
        m_state    = deflateReset(&m_stream);
        if (m_state != Z_OK) {
            throw std::runtime_error("Failed to reset zlib compressor " + std::to_string(m_state));
        }
    }

    ~zlib_compressor_base() {
        // Only call deflateEnd if initialization was successful
        // Calling deflateEnd on an uninitialized stream can cause crashes
        if (m_initialized) {
            (void) deflateEnd(&m_stream);
        }
    }

private:
    int                m_state;
    z_stream           m_stream;
    const std::string &m_algorithm;
    bool               m_initialized;
    bool               m_flushing = false; ///< a flush filled the output buffer and may still hold output
};

// A shared base class for the gzip and deflate decompressors
class zlib_decompressor_base : public decompress_provider {
public:
    zlib_decompressor_base(int windowBits)
        : m_state{Z_STREAM_ERROR}
        , m_window_bits{windowBits}
        , m_algorithm(windowBits >= 16 ? gzip_name() : deflate_name())
        , m_initialized{false} {
        // Initialize the z_stream structure to zero before use
        std::memset(&m_stream, 0, sizeof(m_stream));

        m_state = inflateInit2(&m_stream, windowBits);
        if (m_state != Z_OK) {
            m_initialized = false;
            throw std::runtime_error("Failed to initialize zlib decompressor: error " + std::to_string(m_state));
        }
        m_initialized = true;
    }

    const std::string &
    algorithm() const {
        return m_algorithm;
    }

    size_t
    decompress(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size, operation_hint hint, size_t &input_bytes_processed,
               bool &done) {
        if (!m_initialized) {
            throw std::runtime_error("Decompressor not properly initialized");
        }

        // An empty input is not "nothing to do": inflate may still hold output the previous call had no room for
        // (a match copy cut by a full buffer). Only a finished stream returns at once; an empty call with nothing
        // pending comes back from inflate as Z_BUF_ERROR, which is not an error, and produces nothing.
        if (m_state == Z_STREAM_END) {
            input_bytes_processed = 0;
            done                  = true;
            return 0;
        }

        if (m_state != Z_OK && m_state != Z_BUF_ERROR && m_state != Z_STREAM_ERROR) {
            throw std::runtime_error("Prior unrecoverable decompression stream error " + std::to_string(m_state));
        }

        // As the compressor: zlib is handed what its 32-bit uInt counts and the contract reports what it took -- this
        // threw past 4 GiB (Huly QB-1004) -- and only a call whose input zlib saw whole asks for Z_FINISH.
        const std::size_t avail_in  = (std::min) (input_size, qb::compression::detail::zlib_max_chunk);
        const std::size_t avail_out = (std::min) (output_size, qb::compression::detail::zlib_max_chunk);
        const bool        finishing = hint == operation_hint::is_last && avail_in == input_size;
        m_stream.next_in            = const_cast<uint8_t *>(input);
        m_stream.avail_in           = static_cast<uInt>(avail_in);
        m_stream.next_out           = const_cast<uint8_t *>(output);
        m_stream.avail_out          = static_cast<uInt>(avail_out);

        m_state = inflate(&m_stream, finishing ? Z_FINISH : Z_PARTIAL_FLUSH);
        if (m_state != Z_OK && m_state != Z_STREAM_ERROR && m_state != Z_STREAM_END && m_state != Z_BUF_ERROR) {
            // Z_BUF_ERROR is a success code for Z_FINISH, and the caller can continue as
            // if operation_hint::is_last was not given
            throw std::runtime_error("Unrecoverable decompression stream error " + std::to_string(m_state));
        }

        input_bytes_processed = avail_in - m_stream.avail_in;
        done                  = (m_state == Z_STREAM_END);
        return avail_out - m_stream.avail_out;
    }

    void
    reset() {
        if (!m_initialized) {
            throw std::runtime_error("Decompressor not properly initialized");
        }
        // The window asked for at the start: inflateReset() keeps, before zlib 1.4, the one the last header named when 0
        // was asked for, and a stream of a larger window is then refused (Huly QB-1476).
        m_state = inflateReset2(&m_stream, m_window_bits);
        if (m_state != Z_OK) {
            throw std::runtime_error("Failed to reset zlib decompressor " + std::to_string(m_state));
        }
    }

    ~zlib_decompressor_base() {
        // Only call inflateEnd if initialization was successful
        if (m_initialized) {
            (void) inflateEnd(&m_stream);
        }
    }

private:
    int                m_state;
    const int          m_window_bits;
    z_stream           m_stream;
    const std::string &m_algorithm;
    bool               m_initialized;
};

class gzip_compressor : public zlib_compressor_base {
public:
    gzip_compressor()
        : zlib_compressor_base(31) // 15 is MAX_WBITS in zconf.h; add 16 for gzip
    {}

    gzip_compressor(int compressionLevel, int method, int strategy, int memLevel)
        : zlib_compressor_base(31, compressionLevel, method, strategy, memLevel) {}
};

class gzip_decompressor : public zlib_decompressor_base {
public:
    gzip_decompressor()
        : zlib_decompressor_base(31) // 15 is MAX_WBITS in zconf.h; add 16 for gzip
    {}
};

class deflate_compressor : public zlib_compressor_base {
public:
    deflate_compressor()
        : zlib_compressor_base(15) // 15 is MAX_WBITS in zconf.h
    {}

    deflate_compressor(int compressionLevel, int method, int strategy, int memLevel)
        : zlib_compressor_base(15, compressionLevel, method, strategy, memLevel) {}
};

class deflate_decompressor : public zlib_decompressor_base {
public:
    deflate_decompressor()
        : zlib_decompressor_base(0) // deflate auto-detect
    {}
};

// zstd and brotli (Huly QB-79) honour the provider contract the zlib pair defines above: an `is_last` call finishes
// the stream and is repeated until `done`; a call without `is_last` flushes what the input produced; a decompress
// call with no input still hands back output an earlier call had no room for; a finished stream returns at once.
#if defined(QB_HAS_ZSTD)
static const std::string &
zstd_name() {
    static const kept<std::string> name(algorithm::ZSTD);
    return *name;
}

class zstd_compressor final : public compress_provider {
public:
    explicit zstd_compressor(int level)
        : m_ctx(ZSTD_createCCtx()) {
        if (!m_ctx)
            throw std::runtime_error("Failed to create a zstd compression context");
        const std::size_t r = ZSTD_CCtx_setParameter(m_ctx, ZSTD_c_compressionLevel, level);
        if (ZSTD_isError(r)) {
            ZSTD_freeCCtx(m_ctx);
            throw std::runtime_error(std::string("zstd refused compression level ") + std::to_string(level) + ": " + ZSTD_getErrorName(r));
        }
    }

    zstd_compressor(const zstd_compressor &)            = delete;
    zstd_compressor &operator=(const zstd_compressor &) = delete;

    ~zstd_compressor() override {
        ZSTD_freeCCtx(m_ctx);
    }

    const std::string &
    algorithm() const override {
        return zstd_name();
    }

    std::size_t
    compress(const uint8_t *input, std::size_t input_size, uint8_t *output, std::size_t output_size, operation_hint hint,
             std::size_t &input_bytes_processed, bool &done) override {
        // An empty call without `is_last` drains a flush the previous call had no room to complete (Huly QB-355).
        if (m_done || (hint != operation_hint::is_last && !input_size && !m_flushing)) {
            input_bytes_processed = 0;
            done                  = m_done;
            return 0;
        }
        ZSTD_inBuffer           in{input, input_size, 0};
        ZSTD_outBuffer          out{output, output_size, 0};
        const ZSTD_EndDirective mode      = (hint == operation_hint::is_last) ? ZSTD_e_end : ZSTD_e_flush;
        const std::size_t       remaining = ZSTD_compressStream2(m_ctx, &out, &in, mode);
        if (ZSTD_isError(remaining))
            throw std::runtime_error(std::string("zstd compression error: ") + ZSTD_getErrorName(remaining));
        input_bytes_processed = in.pos;
        m_flushing            = (mode == ZSTD_e_flush && remaining > 0); // bytes the flush could not write yet
        m_done                = (mode == ZSTD_e_end && remaining == 0 && in.pos == in.size);
        done                  = m_done;
        return out.pos;
    }

    void
    reset() override {
        ZSTD_CCtx_reset(m_ctx, ZSTD_reset_session_only);
        m_done     = false;
        m_flushing = false;
    }

private:
    ZSTD_CCtx *m_ctx;
    bool       m_done     = false;
    bool       m_flushing = false; ///< a flush is still draining
};

class zstd_decompressor final : public decompress_provider {
public:
    zstd_decompressor()
        : m_ctx(ZSTD_createDCtx()) {
        if (!m_ctx)
            throw std::runtime_error("Failed to create a zstd decompression context");
    }

    zstd_decompressor(const zstd_decompressor &)            = delete;
    zstd_decompressor &operator=(const zstd_decompressor &) = delete;

    ~zstd_decompressor() override {
        ZSTD_freeDCtx(m_ctx);
    }

    const std::string &
    algorithm() const override {
        return zstd_name();
    }

    std::size_t
    decompress(const uint8_t *input, std::size_t input_size, uint8_t *output, std::size_t output_size, operation_hint,
               std::size_t &input_bytes_processed, bool &done) override {
        if (m_done) {
            input_bytes_processed = 0;
            done                  = true;
            return 0;
        }
        ZSTD_inBuffer     in{input, input_size, 0};
        ZSTD_outBuffer    out{output, output_size, 0};
        const std::size_t r = ZSTD_decompressStream(m_ctx, &out, &in);
        if (ZSTD_isError(r))
            throw std::runtime_error(std::string("zstd decompression error: ") + ZSTD_getErrorName(r));
        input_bytes_processed = in.pos;
        m_done                = (r == 0); // a frame fully decoded AND flushed
        done                  = m_done;
        return out.pos;
    }

    void
    reset() override {
        ZSTD_DCtx_reset(m_ctx, ZSTD_reset_session_only);
        m_done = false;
    }

private:
    ZSTD_DCtx *m_ctx;
    bool       m_done = false;
};
#endif // QB_HAS_ZSTD

#if defined(QB_HAS_BROTLI)
static const std::string &
brotli_name() {
    static const kept<std::string> name(algorithm::BROTLI);
    return *name;
}

class brotli_compressor final : public compress_provider {
public:
    brotli_compressor(int quality, int window_bits)
        : m_quality(quality)
        , m_window_bits(window_bits) {
        open();
    }

    brotli_compressor(const brotli_compressor &)            = delete;
    brotli_compressor &operator=(const brotli_compressor &) = delete;

    ~brotli_compressor() override {
        BrotliEncoderDestroyInstance(m_state);
    }

    const std::string &
    algorithm() const override {
        return brotli_name();
    }

    std::size_t
    compress(const uint8_t *input, std::size_t input_size, uint8_t *output, std::size_t output_size, operation_hint hint,
             std::size_t &input_bytes_processed, bool &done) override {
        if (m_done || (hint != operation_hint::is_last && !input_size && !m_flushing)) {
            input_bytes_processed = 0;
            done                  = m_done;
            return 0;
        }
        // brotli refuses a change of operation, or a longer input, while a flush or the finish is still draining: a
        // flush that did not fit goes on draining -- fed only what is left of ITS input -- before anything else, and
        // once the finish has begun every call finishes.
        if (!m_started) {
            m_started = true;
#if defined(_WIN32)
            if (hint == operation_hint::is_last)
                fit_window(input_size);
#endif
        }
        BrotliEncoderOperation op   = BROTLI_OPERATION_FLUSH;
        std::size_t            feed = input_size;
        if (m_flushing)
            feed = (std::min) (input_size, m_flush_left);
        else if (m_finishing || hint == operation_hint::is_last) {
            op          = BROTLI_OPERATION_FINISH;
            m_finishing = true;
        }
        std::size_t    avail_in  = feed;
        const uint8_t *next_in   = input;
        std::size_t    avail_out = output_size;
        uint8_t       *next_out  = output;
        if (!BrotliEncoderCompressStream(m_state, op, &avail_in, &next_in, &avail_out, &next_out, nullptr))
            throw std::runtime_error("brotli compression error");
        input_bytes_processed = feed - avail_in;
        if (op == BROTLI_OPERATION_FLUSH) {
            m_flush_left = avail_in;
            m_flushing   = avail_in > 0 || BrotliEncoderHasMoreOutput(m_state);
        }
        m_done = (op == BROTLI_OPERATION_FINISH && BrotliEncoderIsFinished(m_state));
        done   = m_done;
        return output_size - avail_out;
    }

    void
    reset() override {
        // brotli has no reset: a fresh encoder with the same parameters
        BrotliEncoderDestroyInstance(m_state);
        m_state = nullptr;
        open();
        m_started    = false;
        m_done       = false;
        m_flushing   = false;
        m_finishing  = false;
        m_flush_left = 0;
    }

private:
#if defined(_WIN32)
    // A stream given whole in its first call -- a response body -- needs no window wider than itself, and at 16 bits
    // or under brotli takes a far lighter hasher. On Windows the wide hasher's allocation lands on fresh pages at every
    // stream: fitted, a 4 KiB body compressed 7 times faster (268 -> 38 us) and a 64 KiB one 20 % faster, at the same
    // ratio. glibc reuses the block, and there the light hasher is the slower one (4 KiB 30 -> 33 us, measured through
    // brotli's own API), so only Windows fits (Huly QB-93). Nothing is encoded yet, so the parameter still applies;
    // were it refused, the configured window would stay, as correct and only slower.
    void
    fit_window(std::size_t input_size) {
        int bits = BROTLI_MIN_WINDOW_BITS;
        while (bits < m_window_bits && (std::size_t{1} << bits) < input_size)
            ++bits;
        static_cast<void>(BrotliEncoderSetParameter(m_state, BROTLI_PARAM_LGWIN, static_cast<uint32_t>(bits)));
    }
#endif

    void
    open() {
        m_state = BrotliEncoderCreateInstance(nullptr, nullptr, nullptr);
        if (!m_state)
            throw std::runtime_error("Failed to create a brotli encoder");
        if (!BrotliEncoderSetParameter(m_state, BROTLI_PARAM_QUALITY, static_cast<uint32_t>(m_quality))
            || !BrotliEncoderSetParameter(m_state, BROTLI_PARAM_LGWIN, static_cast<uint32_t>(m_window_bits))) {
            BrotliEncoderDestroyInstance(m_state);
            m_state = nullptr;
            throw std::runtime_error("brotli refused quality " + std::to_string(m_quality) + " / window " + std::to_string(m_window_bits));
        }
    }

    BrotliEncoderState *m_state = nullptr;
    int                 m_quality;
    int                 m_window_bits;
    bool                m_started    = false; ///< the first call has come (the window is fixed from then on)
    bool                m_done       = false;
    bool                m_flushing   = false; ///< a flush is still draining
    bool                m_finishing  = false; ///< the finish has begun
    std::size_t         m_flush_left = 0;     ///< what the draining flush has not taken of its own input
};

class brotli_decompressor final : public decompress_provider {
public:
    brotli_decompressor() {
        open();
    }

    brotli_decompressor(const brotli_decompressor &)            = delete;
    brotli_decompressor &operator=(const brotli_decompressor &) = delete;

    ~brotli_decompressor() override {
        BrotliDecoderDestroyInstance(m_state);
    }

    const std::string &
    algorithm() const override {
        return brotli_name();
    }

    std::size_t
    decompress(const uint8_t *input, std::size_t input_size, uint8_t *output, std::size_t output_size, operation_hint,
               std::size_t &input_bytes_processed, bool &done) override {
        if (m_done) {
            input_bytes_processed = 0;
            done                  = true;
            return 0;
        }
        std::size_t               avail_in  = input_size;
        const uint8_t            *next_in   = input;
        std::size_t               avail_out = output_size;
        uint8_t                  *next_out  = output;
        const BrotliDecoderResult r         = BrotliDecoderDecompressStream(m_state, &avail_in, &next_in, &avail_out, &next_out, nullptr);
        if (r == BROTLI_DECODER_RESULT_ERROR)
            throw std::runtime_error(std::string("brotli decompression error: ")
                                     + BrotliDecoderErrorString(BrotliDecoderGetErrorCode(m_state)));
        input_bytes_processed = input_size - avail_in;
        m_done                = (r == BROTLI_DECODER_RESULT_SUCCESS);
        done                  = m_done;
        return output_size - avail_out;
    }

    void
    reset() override {
        BrotliDecoderDestroyInstance(m_state);
        m_state = nullptr;
        open();
        m_done = false;
    }

private:
    void
    open() {
        m_state = BrotliDecoderCreateInstance(nullptr, nullptr, nullptr);
        if (!m_state)
            throw std::runtime_error("Failed to create a brotli decoder");
    }

    BrotliDecoderState *m_state = nullptr;
    bool                m_done  = false;
};
#endif // QB_HAS_BROTLI

#endif // QB_HAS_COMPRESSION

// Generic internal implementation of the compress_factory API
class generic_compress_factory : public compress_factory {
public:
    ~generic_compress_factory() noexcept {}
    generic_compress_factory(const std::string &algorithm, std::function<std::unique_ptr<compress_provider>()> make_compressor)
        : m_algorithm(algorithm)
        , _make_compressor(make_compressor) {}

    const std::string &
    algorithm() const {
        return m_algorithm;
    }

    std::unique_ptr<compress_provider>
    make_compressor() const {
        return _make_compressor();
    }

private:
    const std::string                                   m_algorithm;
    std::function<std::unique_ptr<compress_provider>()> _make_compressor;
};

// Generic internal implementation of the decompress_factory API
class generic_decompress_factory : public decompress_factory {
public:
    ~generic_decompress_factory() noexcept {}
    generic_decompress_factory(const std::string &algorithm, uint16_t weight,
                               std::function<std::unique_ptr<decompress_provider>()> make_decompressor)
        : m_algorithm(algorithm)
        , m_weight(weight)
        , _make_decompressor(make_decompressor) {}

    const std::string &
    algorithm() const {
        return m_algorithm;
    }

    uint16_t
    weight() const {
        return m_weight;
    }

    std::unique_ptr<decompress_provider>
    make_decompressor() const {
        return _make_decompressor();
    }

private:
    const std::string                                     m_algorithm;
    uint16_t                                              m_weight;
    std::function<std::unique_ptr<decompress_provider>()> _make_decompressor;
};

// "Private" algorithm-to-factory tables for namespace static helpers. The order is the server's preference where a
// client leaves the choice to it (qbm-http answers `Accept-Encoding: *` with the first): gzip and deflate first, so a
// build with the opt-in codecs (Huly QB-79) negotiates exactly what it did before unless a client asks for them.
using compress_factories_t   = std::vector<std::shared_ptr<compress_factory>>;
using decompress_factories_t = std::vector<std::shared_ptr<decompress_factory>>;

static compress_factories_t
make_compress_factories() {
    compress_factories_t factories;
#if defined(QB_HAS_COMPRESSION)
    factories.push_back(std::make_shared<generic_compress_factory>(
        algorithm::GZIP, []() -> std::unique_ptr<compress_provider> { return std::make_unique<gzip_compressor>(); }));
    factories.push_back(std::make_shared<generic_compress_factory>(
        algorithm::DEFLATE, []() -> std::unique_ptr<compress_provider> { return std::make_unique<deflate_compressor>(); }));
#if defined(QB_HAS_ZSTD)
    factories.push_back(std::make_shared<generic_compress_factory>(
        algorithm::ZSTD, []() -> std::unique_ptr<compress_provider> { return std::make_unique<zstd_compressor>(3); }));
#endif
#if defined(QB_HAS_BROTLI)
    factories.push_back(std::make_shared<generic_compress_factory>(
        algorithm::BROTLI, []() -> std::unique_ptr<compress_provider> { return std::make_unique<brotli_compressor>(5, 22); }));
#endif
#endif // QB_HAS_COMPRESSION
    return factories;
}

static decompress_factories_t
make_decompress_factories() {
    decompress_factories_t factories;
#if defined(QB_HAS_COMPRESSION)
    factories.push_back(std::make_shared<generic_decompress_factory>(
        algorithm::GZIP, 500, []() -> std::unique_ptr<decompress_provider> { return std::make_unique<gzip_decompressor>(); }));
    factories.push_back(std::make_shared<generic_decompress_factory>(
        algorithm::DEFLATE, 500, []() -> std::unique_ptr<decompress_provider> { return std::make_unique<deflate_decompressor>(); }));
#if defined(QB_HAS_ZSTD)
    factories.push_back(std::make_shared<generic_decompress_factory>(
        algorithm::ZSTD, 500, []() -> std::unique_ptr<decompress_provider> { return std::make_unique<zstd_decompressor>(); }));
#endif
#if defined(QB_HAS_BROTLI)
    factories.push_back(std::make_shared<generic_decompress_factory>(
        algorithm::BROTLI, 500, []() -> std::unique_ptr<decompress_provider> { return std::make_unique<brotli_decompressor>(); }));
#endif
#endif // QB_HAS_COMPRESSION
    return factories;
}

static const compress_factories_t &
compress_factories() {
    static const kept<compress_factories_t> factories(make_compress_factories());
    return *factories;
}

static const decompress_factories_t &
decompress_factories() {
    static const kept<decompress_factories_t> factories(make_decompress_factories());
    return *factories;
}

bool
supported() {
#if defined(QB_HAS_COMPRESSION)
    return true;
#else
    return false;
#endif
}

bool
algorithm::supported([[maybe_unused]] const std::string &algorithm) {
    // The names of the tables above, and not the tables, which the first to need them builds: a question asks for no memory.
#if defined(QB_HAS_COMPRESSION)
    if (iequals(algorithm, GZIP) || iequals(algorithm, DEFLATE))
        return true;
#if defined(QB_HAS_ZSTD)
    if (iequals(algorithm, ZSTD))
        return true;
#endif
#if defined(QB_HAS_BROTLI)
    if (iequals(algorithm, BROTLI))
        return true;
#endif
#endif // QB_HAS_COMPRESSION
    return false;
}

static std::unique_ptr<compress_provider>
_make_compressor(const std::vector<std::shared_ptr<compress_factory>> &factories, const std::string &algorithm) {
    for (auto &factory : factories) {
        if (factory && iequals(algorithm, factory->algorithm())) {
            return factory->make_compressor();
        }
    }

    return std::unique_ptr<compress_provider>();
}

std::unique_ptr<compress_provider>
make_compressor(const std::string &algorithm) {
    return _make_compressor(compress_factories(), algorithm);
}

static std::unique_ptr<decompress_provider>
_make_decompressor(const std::vector<std::shared_ptr<decompress_factory>> &factories, const std::string &algorithm) {
    for (auto &factory : factories) {
        if (factory && iequals(algorithm, factory->algorithm())) {
            return factory->make_decompressor();
        }
    }

    return std::unique_ptr<decompress_provider>();
}

std::unique_ptr<decompress_provider>
make_decompressor(const std::string &algorithm) {
    return _make_decompressor(decompress_factories(), algorithm);
}

const std::vector<std::shared_ptr<compress_factory>>
get_compress_factories() {
    return compress_factories();
}

std::shared_ptr<compress_factory>
get_compress_factory(const std::string &algorithm) {
    for (auto &factory : compress_factories()) {
        if (iequals(algorithm, factory->algorithm())) {
            return factory;
        }
    }

    return std::shared_ptr<compress_factory>();
}

const std::vector<std::shared_ptr<decompress_factory>>
get_decompress_factories() {
    return decompress_factories();
}

std::shared_ptr<decompress_factory>
get_decompress_factory(const std::string &algorithm) {
    for (auto &factory : decompress_factories()) {
        if (iequals(algorithm, factory->algorithm())) {
            return factory;
        }
    }

    return std::shared_ptr<decompress_factory>();
}

std::unique_ptr<compress_provider>
make_gzip_compressor(int compressionLevel, int method, int strategy, int memLevel) {
#if defined(QB_HAS_COMPRESSION)
    return std::make_unique<gzip_compressor>(compressionLevel, method, strategy, memLevel);
#else  // QB_HAS_COMPRESSION
    (void) compressionLevel;
    (void) method;
    (void) strategy;
    (void) memLevel;
    return std::unique_ptr<compress_provider>();
#endif // QB_HAS_COMPRESSION
}

std::unique_ptr<compress_provider>
make_deflate_compressor(int compressionLevel, int method, int strategy, int memLevel) {
#if defined(QB_HAS_COMPRESSION)
    return std::make_unique<deflate_compressor>(compressionLevel, method, strategy, memLevel);
#else  // QB_HAS_COMPRESSION
    (void) compressionLevel;
    (void) method;
    (void) strategy;
    (void) memLevel;
    return std::unique_ptr<compress_provider>();
#endif // QB_HAS_COMPRESSION
}

std::unique_ptr<compress_provider>
make_zstd_compressor(int level) {
#if defined(QB_HAS_COMPRESSION) && defined(QB_HAS_ZSTD)
    return std::make_unique<zstd_compressor>(level);
#else
    (void) level;
    return std::unique_ptr<compress_provider>();
#endif
}

std::unique_ptr<compress_provider>
make_brotli_compressor(int quality, int window_bits) {
#if defined(QB_HAS_COMPRESSION) && defined(QB_HAS_BROTLI)
    return std::make_unique<brotli_compressor>(quality, window_bits);
#else
    (void) quality;
    (void) window_bits;
    return std::unique_ptr<compress_provider>();
#endif
}
} // namespace builtin

std::shared_ptr<compress_factory>
make_compress_factory(const std::string &algorithm, std::function<std::unique_ptr<compress_provider>()> make_compressor) {
    return std::make_shared<builtin::generic_compress_factory>(algorithm, make_compressor);
}

std::shared_ptr<decompress_factory>
make_decompress_factory(const std::string &algorithm, uint16_t weight,
                        std::function<std::unique_ptr<decompress_provider>()> make_decompressor) {
    return std::make_shared<builtin::generic_decompress_factory>(algorithm, weight, make_decompressor);
}
} // namespace compression
} // namespace qb

namespace qb::compression {

// The pipe<char> one-shots append after what the pipe already holds (`out_size` bytes): room for `window` bytes past
// the `produced` ones, which may move the pipe's storage, so the address is taken afresh on every call.
static Bytef *
grow_pipe_output(qb::allocator::pipe<char> &output, std::size_t out_size, std::size_t produced, std::size_t window) {
    const std::size_t room = output.size() - out_size;
    if (room < produced + window)
        output.allocate_back(produced + window - room);
    return reinterpret_cast<Bytef *>(output.begin() + out_size + produced);
}

/// The input of a one-shot over `output`: `data`, or a copy of it in `own` when it lies in `output` itself -- zlib keeps
/// the address of its input from one window to the next, and a window may move the pipe (Huly QB-1284).
static const char *
steady_input(qb::allocator::pipe<char> const &output, const char *data, std::size_t size, std::string &own) {
    if (std::less_equal<const char *>{}(output.begin(), data) && std::less<const char *>{}(data, output.end()))
        return own.assign(data, size).data();
    return data;
}

template <>
size_t
compress(qb::allocator::pipe<char> &output, const char *data, std::size_t size, int level, int window_bits) {
    std::string own;
    data                       = steady_input(output, data, size, own);
    const std::size_t out_size = output.size();
    try {
        const std::size_t size_compressed =
            detail::deflate_into(data, size, level, window_bits, [&output, out_size](std::size_t produced, std::size_t window) {
                return grow_pipe_output(output, out_size, produced, window);
            });
        output.free_back(output.size() - (size_compressed + out_size));
        return size_compressed;
    } catch (...) {
        output.free_back(output.size() - out_size); // a call that fails leaves the pipe as it found it
        throw;
    }
}

template <>
size_t
uncompress(qb::allocator::pipe<char> &output, const char *data, std::size_t size, std::size_t max, int window_bits) {
    // Empty input decompresses to nothing. Return early: with size == 0 the
    // decode loop computes a window of 2*size = 0, so avail_out stays 0 every
    // iteration and the loop on a full window never terminates (hang).
    if (size == 0)
        return 0;

    std::string own;
    data                       = steady_input(output, data, size, own);
    const std::size_t out_size = output.size();
    try {
        const std::size_t size_uncompressed =
            detail::inflate_into(data, size, max, window_bits, [&output, out_size](std::size_t produced, std::size_t window) {
                return grow_pipe_output(output, out_size, produced, window);
            });
        output.free_back(output.size() - (size_uncompressed + out_size));
        return size_uncompressed;
    } catch (...) {
        output.free_back(output.size() - out_size); // a call that fails leaves the pipe as it found it
        throw;
    }
}

namespace deflate {

template <>
size_t
compress(qb::allocator::pipe<char> &output, const char *data, std::size_t size, int level) {
    constexpr int window_bits = 15; // bits for deflate

    return compression::compress(output, data, size, level, window_bits);
}

std::string
compress(const char *data, std::size_t size, int level) {
    std::string output;
    compress(output, data, size, level);
    return output;
}

template <>
size_t
uncompress(qb::allocator::pipe<char> &output, const char *data, std::size_t size, std::size_t max) {
    constexpr int window_bits = 0; // deflate

    return compression::uncompress(output, data, size, max, window_bits);
}

std::string
uncompress(const char *data, std::size_t size) {
    std::string output;
    uncompress(output, data, size);
    return output;
}

} // namespace deflate

namespace gzip {

template <>
size_t
compress(qb::allocator::pipe<char> &output, const char *data, std::size_t size, int level) {
    constexpr int window_bits = 15 + 16; // gzip with windowbits of 15

    return compression::compress(output, data, size, level, window_bits);
}

std::string
compress(const char *data, std::size_t size, int level) {
    std::string output;
    compress(output, data, size, level);
    return output;
}

template <>
size_t
uncompress(qb::allocator::pipe<char> &output, const char *data, std::size_t size, std::size_t max) {
    constexpr int window_bits = 15 + 32; // auto with windowbits of 15

    return compression::uncompress(output, data, size, max, window_bits);
}

std::string
uncompress(const char *data, std::size_t size) {
    std::string output;
    uncompress(output, data, size);
    return output;
}

} // namespace gzip

} // namespace qb::compression

namespace qb::allocator {

template <>
pipe<char> &
pipe<char>::put(qb::compression::deflate::to_compress &info) {
    qb::compression::deflate::compress(*this, info);
    return *this;
}

template <>
pipe<char> &
pipe<char>::put(qb::compression::deflate::to_uncompress &info) {
    qb::compression::deflate::uncompress(*this, info);
    return *this;
}

template <>
pipe<char> &
pipe<char>::put(qb::compression::gzip::to_compress &info) {
    qb::compression::gzip::compress(*this, info);
    return *this;
}

template <>
pipe<char> &
pipe<char>::put(qb::compression::gzip::to_uncompress &info) {
    qb::compression::gzip::uncompress(*this, info);
    return *this;
}

} // namespace qb::allocator