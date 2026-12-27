/**
 * @file qb/io/protocol/base.h
 * @brief Base protocol implementations for message framing in the QB IO system.
 *
 * This file defines fundamental protocol templates used for common message framing
 * techniques, such as messages terminated by specific byte(s) or messages
 * prefixed by their size. These serve as building blocks for more specific
 * application-level or data-format-level protocols.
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

#ifndef QB_IO_PROT_BASE_H_
#define QB_IO_PROT_BASE_H_
#include <bit>
#include <memory>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <qb/system/allocator/pipe.h>
#include "../config.h"
#include "../async/protocol.h"
// qb::detail::octet_blocks compares blocks of octets with the vectors every processor of the architecture has. With cl for
// arm64 it does not: no program of that build has been run, and it takes the 64-bit words of any other architecture.
#if defined(__SSE2__) || (defined(_M_X64) && !defined(_M_ARM64EC)) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#if defined(_MSC_VER) && !defined(__clang__) && defined(_M_X64)
#include <intrin.h> // _tzcnt_u64
#endif
#define QB_OCTET_BLOCKS_SSE2 1
#elif defined(__aarch64__) && defined(__ARM_NEON) && !defined(__AARCH64EB__)
#include <arm_neon.h>
#define QB_OCTET_BLOCKS_NEON 1
#endif
// For a function that stands apart for its name and has one caller: inlined by every compiler, MSVC too.
#if defined(_MSC_VER) && !defined(__clang__)
#define QB_OCTET_SEARCH_INLINE QB_MSVC_FORCEINLINE
#else
#define QB_OCTET_SEARCH_INLINE QB_GNU_ALWAYS_INLINE
#endif

namespace qb::detail {

/**
 * @brief Blocks of eight, sixteen and sixty-four octets compared with one value, on any architecture.
 * @details `eight()` and `sixteen()` answer a mask: zero when no octet of the block is `end`, else `eight_bits`
 *          (`sixteen_bits`) bits an octet, the first octet in the lowest ones, set where the octet is `end`. Each reads the
 *          octets of its name and none past them, at any alignment. `octet_blocks` names the version the unit uses: a type of
 *          another name for each, since two units of a program may be built with vectors and without.
 */
struct portable_octet_blocks {
    static constexpr unsigned    eight_bits    = 1;
    static constexpr unsigned    sixteen_bits  = 1;
    static constexpr std::size_t inline_steps  = 0;     /**< Steps of sixty-four octets before `memchr` takes over; 0: none */
    static constexpr bool        sixteen_first = false; /**< A read of more than 64 octets: `sixteen()` first, a bit an octet */

    QB_GNU_ALWAYS_INLINE static std::uint64_t
    eight(const char *const p, const char end) noexcept {
        std::uint64_t word = 0; // the first octet in the lowest bits, whatever the order of the octets of a word
        if constexpr (std::endian::native == std::endian::little)
            std::memcpy(&word, p, sizeof word);
        else {
            for (unsigned i = 0; i != 8; ++i)
                word |= static_cast<std::uint64_t>(static_cast<unsigned char>(p[i])) << (8 * i);
        }
        constexpr std::uint64_t low = 0x7f7f7f7f7f7f7f7fu;
        word ^= 0x0101010101010101u * static_cast<unsigned char>(end);
        // The high bit of each octet that is zero, and of no other: the sum carries out of no octet.
        const std::uint64_t zero = ~(((word & low) + low) | word | low);
        return ((zero >> 7) * 0x0102040810204080u) >> 56;
    }

    QB_GNU_ALWAYS_INLINE static std::uint64_t
    sixteen(const char *const p, const char end) noexcept {
        return eight(p, end) | eight(p + 8, end) << 8;
    }

    QB_GNU_ALWAYS_INLINE static bool
    any_of_64(const char *const p, const char end) noexcept {
        return (sixteen(p, end) | sixteen(p + 16, end) | sixteen(p + 32, end) | sixteen(p + 48, end)) != 0;
    }
};

#if defined(QB_OCTET_BLOCKS_SSE2)
/// `portable_octet_blocks` with the sixteen-octet vectors of x86-64.
struct octet_blocks {
    static constexpr unsigned    eight_bits    = 1;
    static constexpr unsigned    sixteen_bits  = 1;
    static constexpr std::size_t inline_steps  = 0;
    static constexpr bool        sixteen_first = true;

    QB_GNU_ALWAYS_INLINE static __m128i
    equal(const char *const p, const __m128i ends) noexcept {
        return _mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i *>(p)), ends);
    }

    QB_GNU_ALWAYS_INLINE static unsigned
    eight(const char *const p, const char end) noexcept {
        const __m128i octets = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(p));
        return static_cast<unsigned>(_mm_movemask_epi8(_mm_cmpeq_epi8(octets, _mm_set1_epi8(end)))) & 0xffu;
    }

    QB_GNU_ALWAYS_INLINE static unsigned
    sixteen(const char *const p, const char end) noexcept {
        return static_cast<unsigned>(_mm_movemask_epi8(equal(p, _mm_set1_epi8(end))));
    }

    QB_GNU_ALWAYS_INLINE static bool
    any_of_64(const char *const p, const char end) noexcept {
        const __m128i ends   = _mm_set1_epi8(end);
        const __m128i first  = _mm_or_si128(equal(p, ends), equal(p + 16, ends));
        const __m128i second = _mm_or_si128(equal(p + 32, ends), equal(p + 48, ends));
        return _mm_movemask_epi8(_mm_or_si128(first, second)) != 0;
    }
};
#elif defined(QB_OCTET_BLOCKS_NEON)
/// `portable_octet_blocks` with the sixteen-octet vectors of arm64.
struct octet_blocks {
    static constexpr unsigned    eight_bits    = 8;
    static constexpr unsigned    sixteen_bits  = 4;
    static constexpr std::size_t inline_steps  = 64;
    static constexpr bool        sixteen_first = false;

    QB_GNU_ALWAYS_INLINE static uint8x16_t
    equal(const char *const p, const uint8x16_t ends) noexcept {
        return vceqq_u8(vld1q_u8(reinterpret_cast<const std::uint8_t *>(p)), ends);
    }

    /// Four bits an octet of a compare's result.
    QB_GNU_ALWAYS_INLINE static std::uint64_t
    narrowed(const uint8x16_t result) noexcept {
        return vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(result), 4)), 0);
    }

    QB_GNU_ALWAYS_INLINE static std::uint64_t
    eight(const char *const p, const char end) noexcept {
        const uint8x8_t octets = vld1_u8(reinterpret_cast<const std::uint8_t *>(p));
        return vget_lane_u64(vreinterpret_u64_u8(vceq_u8(octets, vdup_n_u8(static_cast<std::uint8_t>(end)))), 0);
    }

    QB_GNU_ALWAYS_INLINE static std::uint64_t
    sixteen(const char *const p, const char end) noexcept {
        return narrowed(equal(p, vdupq_n_u8(static_cast<std::uint8_t>(end))));
    }

    QB_GNU_ALWAYS_INLINE static bool
    any_of_64(const char *const p, const char end) noexcept {
        const uint8x16_t ends   = vdupq_n_u8(static_cast<std::uint8_t>(end));
        const uint8x16_t first  = vorrq_u8(equal(p, ends), equal(p + 16, ends));
        const uint8x16_t second = vorrq_u8(equal(p + 32, ends), equal(p + 48, ends));
        return narrowed(vorrq_u8(first, second)) != 0;
    }
};
#else
using octet_blocks = portable_octet_blocks;
#endif

} // namespace qb::detail

namespace qb::protocol::base {

/**
 * @class byte_terminated
 * @ingroup Protocol
 * @brief Protocol for messages delimited by a specific single byte character.
 *
 * This class implements a protocol where messages are framed by a specific
 * termination byte (e.g., '\0' for null-terminated strings, '\n' for line-based messages).
 * It inherits from `qb::io::async::AProtocol`.
 *
 * It keeps where its search of an incomplete message stopped. A program that empties its input itself, in
 * `on(event::pending_read)` for instance, calls `reset()` on the protocol too: the octets that follow are searched from
 * their start then, however many they are. Without it, that holds only while they are fewer than what was searched.
 *
 * @tparam _IO_ The I/O component type (e.g., a TCP session class) that will use this protocol.
 *              It needs to provide an `in()` method returning a reference to its input buffer (e.g., `qb::allocator::pipe<char>`).
 * @tparam _EndByte The single byte character that marks the end of a message. Defaults to '\0'.
 */
template <typename _IO_, char _EndByte = '\0'>
class byte_terminated : public io::async::AProtocol<_IO_> {
    std::size_t _offset = 0u; /**< Position to resume delimiter search */

    // A program derives its protocol from this class and names its members as it likes: the search's members have names of the
    // kind the language keeps from a program, and `getMessageSize()` declares no other.

    /// The message's size when a compare that began at `from` answered `mask`, `bits` bits an octet. `mask` is not 0: each
    /// caller has tested it.
    template <unsigned bits>
    [[nodiscard]] static std::size_t
    __size_at__(const std::size_t from, const std::uint64_t mask) noexcept {
#if defined(_MSC_VER) && !defined(__clang__) && defined(_M_X64) && !defined(_M_ARM64EC)
        // std::countr_zero() tests at each call which instruction the processor has. One without `tzcnt` reads it as `bsf`,
        // whose answer differs for a mask of 0 alone.
        return from + _tzcnt_u64(mask) / bits + delimiter_size;
#else
        return from + static_cast<unsigned>(std::countr_zero(mask)) / bits + delimiter_size;
#endif
    }

    /// No delimiter in the `size` octets received: the next call starts after them.
    std::size_t
    __none_in__(const std::size_t size) noexcept {
        _offset = size;
        return 0;
    }

    /// The library's search of the `size` octets at `from`, which end the input. The answer is read from the buffer again:
    /// nothing but the object is kept across the call.
    QB_NOINLINE inline std::size_t
    __find_in_library__(const char *const from, const std::size_t size) noexcept {
        const auto *const hit    = static_cast<const char *>(std::memchr(from, _EndByte, size));
        const auto       &buffer = qb::io::async::detail::framed_input(this->_io);
        return hit != nullptr ? static_cast<std::size_t>(hit - buffer.begin()) + delimiter_size : __none_in__(buffer.size());
    }

    /// The same for `__find_past__()`, whose arguments come in this order: a read that ends there moves none for this call.
    QB_NOINLINE static std::size_t
    __hand_over__(const std::size_t size, const char *const from, byte_terminated &self) noexcept {
        return self.__find_in_library__(from, size);
    }

    /// The search of a message that arrives in several reads: from the octets not yet looked at. An input that holds fewer
    /// than were looked at was emptied since -- its transport closed, its object started on another --: from its beginning.
    QB_NOINLINE inline std::size_t
    __resume__(const qb::allocator::pipe<char> &buffer) noexcept {
        const std::size_t size  = buffer.size();
        const char *const first = buffer.begin();
        const auto        left  = static_cast<std::ptrdiff_t>(size - _offset);
        std::size_t       found = 0;
        if (left > 16)
            found = __find_in_library__(first + _offset, static_cast<std::size_t>(left));
        else {
            if (left < 0) [[unlikely]] {
                _offset = 0;
                return __find__<qb::detail::octet_blocks>(buffer);
            }
            for (std::size_t i = _offset; i != size && found == 0; ++i) {
                if (first[i] == _EndByte)
                    found = i + delimiter_size;
            }
        }
        _offset = found != 0 ? 0 : size;
        return found;
    }

    /**
     * What `getMessageSize()` leaves: a read of up to 64 octets with no delimiter in the first 16, or a longer one with none
     * in the octets it looked at -- 4 where steps of 64 are compared here, 16 elsewhere. A block that would pass the last
     * octet is replaced by the sixteen that end the read: some octets are compared twice, none past the read is touched.
     * @tparam Blocks `qb::detail::octet_blocks`, named so that units built with vectors and without do not share this function.
     */
    template <typename Blocks>
    QB_NOINLINE static std::size_t
    __find_past__(const std::size_t size, const char *const first, byte_terminated &self) noexcept {
        if (size <= 16)
            return self.__none_in__(size);
        if constexpr (Blocks::inline_steps == 0 && !Blocks::sixteen_first) {
            if (size > 64) {
                if (const auto mask = Blocks::eight(first + 16, _EndByte))
                    return __size_at__<Blocks::eight_bits>(16, mask);
                return self.__find_in_library__(first + 24, size - 24);
            }
        }
        std::size_t i = 16;
        if constexpr (Blocks::inline_steps != 0) {
            if (size > 64) {
                if (const auto mask = Blocks::sixteen(first + 4, _EndByte))
                    return __size_at__<Blocks::sixteen_bits>(4, mask);
                for (i = 4 + 16; size - i > 64; i += 64) {
                    if (i == 4 + 16 + 64 * Blocks::inline_steps)
                        return __hand_over__(size - i, first + i, self);
                    if (Blocks::any_of_64(first + i, _EndByte)) {
                        // One of the four holds it. Written out: clang's unrolled loop over them takes twice the cycles for the second.
                        if (const auto mask = Blocks::sixteen(first + i, _EndByte))
                            return __size_at__<Blocks::sixteen_bits>(i, mask);
                        if (const auto mask = Blocks::sixteen(first + i + 16, _EndByte))
                            return __size_at__<Blocks::sixteen_bits>(i + 16, mask);
                        if (const auto mask = Blocks::sixteen(first + i + 32, _EndByte))
                            return __size_at__<Blocks::sixteen_bits>(i + 32, mask);
                        if (const auto mask = Blocks::sixteen(first + i + 48, _EndByte))
                            return __size_at__<Blocks::sixteen_bits>(i + 48, mask);
                    }
                }
            }
        }
        const std::size_t last = size - 16;
        for (; i < last; i += 16) {
            if (const auto mask = Blocks::sixteen(first + i, _EndByte))
                return __size_at__<Blocks::sixteen_bits>(i, mask);
        }
        if (const auto mask = Blocks::sixteen(first + last, _EndByte))
            return __size_at__<Blocks::sixteen_bits>(last, mask);
        return self.__none_in__(size);
    }

    /**
     * The search of `getMessageSize()` in a pipe. `getMessageSize()` bears one name in units built with vectors and without:
     * it only calls this function, and what depends on the blocks is here.
     * @tparam Blocks as for `__find_past__()`.
     */
    template <typename Blocks>
    QB_OCTET_SEARCH_INLINE auto
    __find__(const qb::allocator::pipe<char> &buffer) noexcept -> std::size_t {
        if (_offset != 0)
            return __resume__(buffer);
        const std::size_t size = buffer.size();
        if (size == 0)
            return 0;
        const char *const first = buffer.begin();
        if constexpr (Blocks::sixteen_first) {
            if (size > 64) {
                // Several short messages, or a long one: one compare, whose answer the library's search does not repeat.
                // A branch for each of the first eight octets: it is predicted, and the next message waits for no mask.
                if (const auto mask = Blocks::sixteen(first, _EndByte)) {
                    if (mask & 0x01)
                        return 1;
                    if (mask & 0x02)
                        return 2;
                    if (mask & 0x04)
                        return 3;
                    if (mask & 0x08)
                        return 4;
                    if (mask & 0x10)
                        return 5;
                    if (mask & 0x20)
                        return 6;
                    if (mask & 0x40)
                        return 7;
                    if (mask & 0x80)
                        return 8;
                    return __size_at__<1>(0, mask);
                }
                return __find_in_library__(first + 16, size - 16);
            }
        }
        // The first eight octets one by one: a branch each is predicted, and the next message's place waits for no mask.
        if (first[0] == _EndByte)
            return 1;
        if (size > 1 && first[1] == _EndByte)
            return 2;
        if (size < 8) {
            if (size > 2 && first[2] == _EndByte)
                return 3;
            if (size > 3 && first[3] == _EndByte)
                return 4;
            if (size > 4 && first[4] == _EndByte)
                return 5;
            if (size > 5 && first[5] == _EndByte)
                return 6;
            if (size > 6 && first[6] == _EndByte)
                return 7;
        } else {
            if (first[2] == _EndByte)
                return 3;
            if (first[3] == _EndByte)
                return 4;
            if constexpr (Blocks::inline_steps != 0) {
                if (size > 64)
                    return __find_past__<Blocks>(size, first, *this);
            }
            if (first[4] == _EndByte)
                return 5;
            if (first[5] == _EndByte)
                return 6;
            if (first[6] == _EndByte)
                return 7;
            if (first[7] == _EndByte)
                return 8;
            if (size < 16) {
                if (size > 8 && first[8] == _EndByte)
                    return 9;
                if (size > 9 && first[9] == _EndByte)
                    return 10;
                if (size > 10 && first[10] == _EndByte)
                    return 11;
                if (size > 11 && first[11] == _EndByte)
                    return 12;
                if (size > 12 && first[12] == _EndByte)
                    return 13;
                if (size > 13 && first[13] == _EndByte)
                    return 14;
                if (size > 14 && first[14] == _EndByte)
                    return 15;
            } else if (const auto mask = Blocks::eight(first + 8, _EndByte)) {
                return __size_at__<Blocks::eight_bits>(8, mask);
            }
        }
        return __find_past__<Blocks>(size, first, *this);
    }

public:
    static constexpr std::size_t delimiter_size = 1;        /**< Delimiter size (1 byte) */
    static constexpr char        end            = _EndByte; /**< End character */

    /**
     * @brief Default constructor (deleted)
     */
    byte_terminated() = delete;

    /**
     * @brief Virtual destructor
     */
    virtual ~byte_terminated() = default;

    /**
     * @brief Constructor with I/O reference
     *
     * @param io Reference to the I/O object that uses this protocol
     */
    byte_terminated(_IO_ &io) noexcept
        : io::async::AProtocol<_IO_>(io) {}

    /**
     * @brief Calculates the message size without the delimiter
     *
     * @param size Total size including the delimiter
     * @return Message size without the delimiter
     */
    [[nodiscard]] inline std::size_t
    shiftSize(std::size_t const size) const noexcept {
        return size >= delimiter_size ? size - delimiter_size : 0;
    }

    /**
     * @brief Determines the size of the next complete message
     *
     * Searches for the termination byte in the input buffer.
     *
     * @return Message size if found, 0 otherwise
     */
    std::size_t
    getMessageSize() noexcept final {
        const auto &buffer = qb::io::async::detail::framed_input(this->_io);
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(buffer)>, qb::allocator::pipe<char>>) {
            return __find__<qb::detail::octet_blocks>(buffer);
        } else {
            // A custom buffer may expose a non-copyable iterator or an unsized sentinel. One that tells what it holds, by
            // `end() - begin()` or else by `size()`, and holds fewer octets than were looked at was emptied since: searched
            // from its beginning, as a pipe is. One that tells neither is searched from where the last search ended: who
            // empties it calls `reset()`.
            if constexpr (requires { static_cast<std::ptrdiff_t>(buffer.end() - buffer.begin()); }) {
                if (_offset > static_cast<std::size_t>(buffer.end() - buffer.begin())) [[unlikely]]
                    _offset = 0;
            } else if constexpr (requires { static_cast<std::size_t>(buffer.size()); }) {
                if (_offset > static_cast<std::size_t>(buffer.size())) [[unlikely]]
                    _offset = 0;
            }
            auto it = buffer.begin() + _offset;
            while (it != buffer.end()) {
                if (*it == _EndByte) {
                    _offset = 0;
                    return static_cast<std::size_t>(it - buffer.begin()) + delimiter_size;
                }
                ++it;
            }
            _offset = it - buffer.begin();
            return 0;
        }
    }

    /**
     * @brief Resets the protocol state
     */
    void
    reset() noexcept final {
        _offset = 0;
    }
};

/**
 * @class bytes_terminated
 * @ingroup Protocol
 * @brief Protocol for messages delimited by a specific sequence of bytes (a string literal).
 *
 * This class implements a protocol where messages are framed by a specific sequence
 * of bytes, defined via a trait struct providing the `_EndBytes` sequence.
 * For example, it can be used for HTTP-like messages ending in "\r\n\r\n".
 * It inherits from `qb::io::async::AProtocol`. A program that empties its input itself calls `reset()` on the protocol too
 * (see `byte_terminated`).
 *
 * @tparam _IO_ The I/O component type that will use this protocol.
 *              It needs to provide an `in()` method for input buffer access.
 * @tparam _Trait A trait class that must define a static constexpr char array `_EndBytes`
 *                representing the termination sequence (e.g., `struct CRLF { static constexpr char _EndBytes[] = "\r\n"; };`).
 */
template <typename _IO_, typename _Trait>
class bytes_terminated : public io::async::AProtocol<_IO_> {
    static constexpr std::size_t _SizeBytes = sizeof(_Trait::_EndBytes) - 1; /**< Size of the termination sequence */
    static_assert(_SizeBytes > 0, "Delimiter sequence must not be empty");
    std::size_t _offset = 0u; /**< Position to resume delimiter search */

    /// The input holds fewer octets than were looked at: it was emptied since -- its transport closed, its object started
    /// on another. Searched from its beginning.
    QB_NOINLINE QB_COLD auto
    __search_again__() noexcept -> std::size_t {
        _offset = 0;
        return getMessageSize();
    }

public:
    static constexpr std::size_t delimiter_size = _SizeBytes;        /**< Delimiter size */
    static constexpr auto        end            = _Trait::_EndBytes; /**< End sequence */

    /**
     * @brief Default constructor (deleted)
     */
    bytes_terminated() = delete;

    /**
     * @brief Virtual destructor
     */
    virtual ~bytes_terminated() = default;

    /**
     * @brief Constructor with I/O reference
     *
     * @param io Reference to the I/O object that uses this protocol
     */
    bytes_terminated(_IO_ &io) noexcept
        : io::async::AProtocol<_IO_>(io) {}

    /**
     * @brief Calculates the message size without the delimiter
     *
     * @param size Total size including the delimiter
     * @return Message size without the delimiter
     */
    [[nodiscard]] inline std::size_t
    shiftSize(std::size_t const size) const noexcept {
        return size >= delimiter_size ? size - delimiter_size : 0;
    }

    /**
     * @brief Determines the size of the next complete message
     *
     * Searches for the termination sequence in the input buffer.
     *
     * @return Message size if found, 0 otherwise
     */
    std::size_t
    getMessageSize() noexcept final {
        constexpr auto whole  = static_cast<std::ptrdiff_t>(_SizeBytes);
        const auto    &buffer = qb::io::async::detail::framed_input(this->_io);
        const auto     left   = static_cast<std::ptrdiff_t>(buffer.end() - buffer.begin()) - static_cast<std::ptrdiff_t>(_offset); // to look at
        if (left < whole)
            return left >= 0 ? 0 : __search_again__();

        const auto first = buffer.begin();
        auto       i     = first + _offset;
        const auto end   = i + (left - whole + 1);
        do {
            if (!std::memcmp(i, _Trait::_EndBytes, _SizeBytes)) {
                _offset = 0; // reset
                return static_cast<std::size_t>(i - first) + _SizeBytes;
            }
            ++i;
        } while (i != end);
        _offset = static_cast<std::size_t>(i - first);
        return 0;
    }

    /**
     * @brief Resets the protocol state
     */
    void
    reset() noexcept final {
        _offset = 0;
    }
};

/**
 * @class size_as_header
 * @ingroup Protocol
 * @brief Protocol for messages where the payload is preceded by a fixed-size header indicating its length.
 *
 * This class implements a protocol where each message payload is prefixed
 * by an integer header (e.g., `uint8_t`, `uint16_t`, `uint32_t`) that specifies
 * the size of the upcoming payload. It handles network byte order conversion (e.g., `ntohs`, `ntohl`)
 * for 16-bit and 32-bit headers.
 * It inherits from `qb::io::async::AProtocol`.
 *
 * @tparam _IO_ The I/O component type that will use this protocol.
 *              It needs to provide an `in()` method for input buffer access.
 * @tparam _Size The integer type of the size header (e.g., `uint16_t`, `uint32_t`). Defaults to `uint16_t`.
 */
template <typename _IO_, typename _Size = uint16_t>
class size_as_header : public io::async::AProtocol<_IO_> {
    static constexpr std::size_t SIZEOF = sizeof(_Size); /**< Header size */
    _Size                        _size  = 0u;            /**< Size of the message being analyzed */

public:
    /**
     * @brief Default constructor
     */
    size_as_header() = delete;

    /**
     * @brief Constructor with I/O reference
     *
     * @param io Reference to the I/O object that uses this protocol
     */
    size_as_header(_IO_ &io) noexcept
        : io::async::AProtocol<_IO_>(io) {}

    /**
     * @brief Returns the size of the header
     *
     * @return Header size in bytes
     */
    inline std::size_t
    shiftSize() const noexcept {
        return SIZEOF;
    }

    /**
     * @brief Determines the size of the next complete message
     *
     * First reads the header to determine the message size,
     * then waits for the complete message to be available.
     *
     * @return Size of the message if complete, 0 otherwise
     */
    std::size_t
    getMessageSize() noexcept final {
        auto             &buffer  = qb::io::async::detail::framed_input(this->_io);
        const std::size_t pending = buffer.size();
        // `_size` is the size of a message whose header came in an earlier read; a message received whole does not set it.
        if (_size) {
            if (pending < _size)
                return 0;
            return std::exchange(_size, _Size{0});
        }
        if (pending < SIZEOF)
            return 0;
        _Size size;
        std::memcpy(std::addressof(size), buffer.begin(), SIZEOF);
        if constexpr (SIZEOF == 2)
            size = ntohs(size);
        else if constexpr (SIZEOF == 4)
            size = ntohl(size);
        if (!size) {
            this->not_ok();
            return 0;
        }
        buffer.free_front(SIZEOF);
        if (pending - SIZEOF >= size)
            return size;
        _size = size;
        return 0;
    }

    /**
     * @brief Creates a size header for a message
     *
     * Converts the message size into an appropriate header,
     * with endianness conversion if necessary.
     *
     * @param size Size of the message
     * @return Formatted size header
     */
    static _Size
    Header(std::size_t size) {
        static_assert(std::is_unsigned_v<_Size>, "size header must be unsigned");
        if (size > static_cast<std::size_t>(std::numeric_limits<_Size>::max()))
            throw std::runtime_error("payload size exceeds binary protocol header capacity");
        if constexpr (SIZEOF == 2) {
            return htons(static_cast<_Size>(size));
        } else if constexpr (SIZEOF == 4) {
            return htonl(static_cast<_Size>(size));
        } else {
            return static_cast<_Size>(size);
        }
    }

    /**
     * @brief Resets the protocol state
     */
    void
    reset() noexcept final {
        _size = 0;
    }
};

} // namespace qb::protocol::base

#undef QB_OCTET_BLOCKS_SSE2
#undef QB_OCTET_BLOCKS_NEON
#undef QB_OCTET_SEARCH_INLINE

#endif // QB_IO_PROT_BASE_H_
