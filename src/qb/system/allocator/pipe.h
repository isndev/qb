/**
 * @file qb/system/allocator/pipe.h
 * @brief Implementation of a dynamic extensible buffer
 *
 * This file defines the `base_pipe` and `pipe` classes that implement an extensible buffer capable of storing data
 * efficiently with automatic capacity management. These classes are widely used in the asynchronous I/O system for
 * managing input and output data.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - C++ Actor Framework (cpp.actor)
 * @ingroup Container
 */

#ifndef QB_PIPE_H
#define QB_PIPE_H
#include <array>
#include <charconv>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <qb/string.h>
#include <qb/utility/branch_hints.h>
#include <qb/utility/nocopy.h>
#include <qb/utility/part.h>
#include <qb/utility/prefix.h>
#include <string_view>
#include <type_traits>
#include <vector>

namespace qb::allocator {

/**
 * @brief Calculates the number of elements of type U needed to store an element of type
 * T
 *
 * @tparam T Type of the element to store
 * @tparam U Base type of the pipe
 * @return Number of elements of type U needed
 */
template <typename T, typename U>
constexpr auto
getItemSize() {
    return sizeof(T) / sizeof(U) + static_cast<bool>(sizeof(T) % sizeof(U));
}

/**
 * @class base_pipe
 * @brief Base class for the extensible buffer
 *
 * Implements the fundamental functionalities of an extensible buffer:
 * - Automatic memory allocation and deallocation
 * - Capacity management with automatic resizing
 * - Efficient data access for reading and writing
 * - Methods for allocating space at the beginning or end of the buffer
 *
 * @tparam T Type of elements stored in the buffer
 */
template <typename T>
class base_pipe : std::allocator<T> {
    using base_type                          = std::allocator<T>;
    constexpr static const std::size_t _SIZE = 4096; /**< Initial buffer size */

protected:
    std::size_t _begin;      /**< Index of first valid element */
    std::size_t _end;        /**< Index just after the last valid element */
    bool        _flag_front; /**< Indicates if the last allocation was at the beginning */
    std::size_t _capacity;   /**< Total buffer capacity */
    std::size_t _factor;     /**< Buffer expansion factor */
    T          *_data;       /**< Buffer data */

public:
    /**
     * @brief Default constructor
     *
     * Initializes an empty buffer with default capacity
     */
    base_pipe()
        : _begin(0)
        , _end(0)
        , _flag_front(false)
        , _capacity(_SIZE)
        , _factor(1)
        , _data(base_type::allocate(_SIZE)) {}

    /**
     * @brief Copy constructor
     *
     * Copies data from another buffer
     *
     * @param rhs Buffer to copy from
     */
    base_pipe(base_pipe const &rhs)
        : base_type()
        , _begin(0)
        , _end(0)
        , _flag_front(false)
        , _capacity(0)
        , _factor(1)
        , _data(nullptr) {
        // Guard against memcpy(dst, nullptr, 0) when copying an empty pipe:
        // `rhs.begin()` is null when `rhs.size() == 0`, which is UB per the
        // nonnull-attribute on memcpy (flagged by UBSan) even though harmless.
        if (const auto n = rhs.size())
            std::memcpy(allocate_back(n), rhs.begin(), n * sizeof(T));
    }

    /**
     * @brief Move constructor
     *
     * Transfers ownership of data from another buffer
     *
     * @param rhs Buffer to move from
     */
    base_pipe(base_pipe &&rhs) noexcept
        : base_type()
        , _begin(rhs._begin)
        , _end(rhs._end)
        , _flag_front(rhs._flag_front)
        , _capacity(rhs._capacity)
        , _factor(rhs._factor)
        , _data(rhs._data) {
        rhs._begin = rhs._end = 0;
        rhs._flag_front       = false;
        rhs._capacity         = 0;
        rhs._factor           = 1;
        rhs._data             = nullptr;
    }

    /**
     * @brief Copy assignment operator
     */
    base_pipe &
    operator=(base_pipe const &rhs) {
        if (this != &rhs) {
            reset();
            // See the copy ctor: skip the memcpy for an empty source (null begin()).
            if (const auto n = rhs.size())
                std::memcpy(allocate_back(n), rhs.begin(), n * sizeof(T));
        }
        return *this;
    };

    /**
     * @brief Move assignment operator
     *
     * @param rhs Buffer to move from
     * @return Reference to this buffer after move
     */
    base_pipe &
    operator=(base_pipe &&rhs) noexcept {
        // Self-move (`p = std::move(p)`): freeing our buffer and then taking rhs's fields would keep
        // the pointer just freed. A self-move leaves the pipe as it was.
        if (this == &rhs)
            return *this;
        // Guard against deallocating a moved-from buffer (_data == nullptr,
        // _capacity == 0): std::allocator::deallocate requires a pointer that
        // came from allocate(). The destructor already guards the same way.
        if (_capacity)
            base_type::deallocate(_data, _capacity);
        _begin      = rhs._begin;
        _end        = rhs._end;
        _flag_front = rhs._flag_front;
        _capacity   = rhs._capacity;
        _factor     = rhs._factor;
        _data       = rhs._data;
        rhs._begin = rhs._end = 0;
        rhs._flag_front       = false;
        rhs._capacity         = 0;
        rhs._factor           = 1;
        rhs._data             = nullptr;
        return *this;
    }

    /**
     * @brief Destructor
     *
     * Frees memory allocated by the buffer
     */
    ~base_pipe() {
        if (_capacity)
            base_type::deallocate(_data, _capacity);
    }

    /**
     * @brief Returns the total capacity of the buffer
     *
     * @return Capacity in number of elements
     */
    [[nodiscard]] inline std::size_t
    capacity() const noexcept {
        return _capacity;
    }

    /**
     * @brief Returns a pointer to the buffer data
     *
     * @return Pointer to the data
     */
    [[nodiscard]] inline T *
    data() const noexcept {
        return _data;
    }

    /**
     * @brief Returns a pointer to the first valid element
     *
     * @return Pointer to the beginning of valid data
     */
    [[nodiscard]] inline T *
    begin() const noexcept {
        return _data + _begin;
    }

    /**
     * @brief Returns a pointer just after the last valid element
     *
     * @return Pointer to the end of valid data
     */
    [[nodiscard]] inline T *
    end() const noexcept {
        return _data + _end;
    }

    /**
     * @brief Returns a constant pointer to the first valid element
     *
     * @return Constant pointer to the beginning of valid data
     */
    [[nodiscard]] inline const T *
    cbegin() const noexcept {
        return _data + _begin;
    }

    /**
     * @brief Returns a constant pointer just after the last valid element
     *
     * @return Constant pointer to the end of valid data
     */
    [[nodiscard]] inline const T *
    cend() const noexcept {
        return _data + _end;
    }

    /**
     * @brief Returns the number of valid elements in the buffer
     *
     * @return Number of elements
     */
    [[nodiscard]] inline std::size_t
    size() const noexcept {
        return _end - _begin;
    }

    /**
     * @brief Resizes the buffer
     *
     * If the new size is smaller than the current size, excess elements are removed.
     * If the new size is larger, space is allocated at the end of the buffer.
     *
     * @param new_size Desired new size
     */
    void
    resize(std::size_t new_size) {
        if (new_size <= size())
            _end -= size() - new_size;
        else
            allocate_back(new_size - size());
    }

    /**
     * @brief Frees elements at the beginning of the buffer
     *
     * @param size Number of elements to free
     */
    inline void
    free_front(std::size_t const size) noexcept {
        _begin += size;
    }

    /**
     * @brief Frees elements at the end of the buffer
     *
     * @param size Number of elements to free
     */
    inline void
    free_back(std::size_t const size) noexcept {
        _end -= size;
    }

    /**
     * @brief Resets the buffer to a specific position
     *
     * If the specified position is not the end, sets the beginning to this position.
     * Otherwise, completely resets the buffer.
     *
     * @param begin New beginning position
     */
    inline void
    reset(std::size_t const begin) noexcept {
        if (begin != _end)
            _begin = begin;
        else {
            _begin = 0;
            _end   = 0;
        }
    }

    /**
     * @brief Completely resets the buffer
     *
     * Data remains in memory but is marked as invalid
     */
    inline void
    reset() noexcept {
        _begin      = 0;
        _end        = 0;
        _flag_front = false;
    }

    /**
     * @brief Clears the buffer content (alias for reset)
     */
    inline void
    clear() noexcept {
        reset();
    }

    /**
     * @brief Checks if the buffer is empty
     *
     * @return true if the buffer is empty, false otherwise
     */
    inline bool
    empty() const noexcept {
        return _begin == _end;
    }

    /**
     * @brief Frees a specified number of elements
     *
     * Depending on the _flag_front flag, frees at the beginning or end of the buffer
     *
     * @param size Number of elements to free
     */
    inline void
    free(std::size_t const size) noexcept {
        if (_flag_front)
            _begin += size;
        else
            _end -= size;
    }

    /**
     * @brief Allocates space at the end of the buffer
     *
     * Automatically increases capacity if necessary.
     *
     * @param size Number of elements to allocate
     * @return Pointer to the beginning of the allocated space
     * @details Only the room-after-the-last-element case is inline; compacting and growing are `allocate_back_slow()`,
     *          out of line and cold: whole, its size decided whether a caller inlined it (g++ 13: one call more per
     *          echoed message once `onMessage()` lost `noexcept`; Huly QB-1283). Counted, g++ 14: inlined at both
     *          appends of the echo's `*this << a << b`, not in the JSON writer (ten out-of-line calls an iteration);
     *          framing: a heap-held pipe 168.0 -> 161.5 instructions against 3.3.0, a stack-local one 154.0 -> 161.0.
     */
    inline auto *
    allocate_back(std::size_t const size) {
        if (likely(size <= _capacity - _end && _end <= _capacity)) {
            const auto save_index = _end;
            _end += size;
            return _data + save_index;
        }
        return allocate_back_slow(size);
    }

    /**
     * @brief `allocate_back(size)` for a caller that cannot throw: a growth the system refuses is an answer (Huly QB-1284).
     *
     * @param size  Number of elements to allocate.
     * @param place Out: the beginning of the allocated space; null when the growth is refused.
     * @return Whether the space was allocated. Refused, the pipe is as it was: its elements, its capacity, and what it
     *         asks for at its next growth.
     */
    [[nodiscard]] inline bool
    take_back(std::size_t const size, T *&place) noexcept {
        if (likely(size <= _capacity - _end && _end <= _capacity)) {
            const auto save_index = _end;
            _end += size;
            place = _data + save_index;
            return true;
        }
        place = take_back_slow(size);
        return place != nullptr;
    }

    /**
     * @brief `take_back(size, place)` for a copy whose SOURCE may lie inside this pipe: `allocate_back_from()`'s guarantee
     *        for a caller that cannot throw (Huly QB-1284).
     *
     * @param size   Number of elements to allocate.
     * @param source In: where the elements to copy are. Out: where they are now, as `allocate_back_from()` says.
     * @param place  Out: the beginning of the allocated space; null when the growth is refused.
     * @return Whether the space was allocated. Refused, the pipe and `source` are as they were.
     * @details With room after the last element it does what `take_back()` does: nothing moves, the source is not looked at.
     */
    [[nodiscard]] inline bool
    take_back_from(std::size_t const size, T const *&source, T *&place) noexcept {
        if (likely(size <= _capacity - _end && _end <= _capacity)) {
            const auto save_index = _end;
            _end += size;
            place = _data + save_index;
            return true;
        }
        const copy_places at = take_back_from_slow(size, source);
        source               = at.from;
        place                = at.to;
        return place != nullptr;
    }

private:
    /// Where a copy is written, null when the growth is refused, and where it is read. By value: the address of a caller's
    /// local would cost the caller that has room its tail call to `memcpy` (clang) and a larger frame.
    struct copy_places {
        T       *to;
        T const *from;
    };

    /// `take_back_from()` with no room after the last element: `allocate_back_from()`, its `std::bad_alloc` answered by null.
    QB_NOINLINE QB_COLD copy_places
    take_back_from_slow(std::size_t const size, T const *source) noexcept {
        try {
            T *const to = allocate_back_from(size, source);
            return {to, source};
        } catch (std::bad_alloc const &) {
            return {nullptr, source};
        }
    }

    /// `take_back()` with no room after the last element: `allocate_back_slow()`, its `std::bad_alloc` answered by null.
    QB_NOINLINE QB_COLD T *
    take_back_slow(std::size_t const size) noexcept {
        try {
            return allocate_back_slow(size);
        } catch (std::bad_alloc const &) {
            return nullptr;
        }
    }

    /// `allocate_back()` with no room after the last element: the live elements compacted to the front
    /// (`reorder()`), or moved to a larger allocation.
    QB_NOINLINE QB_COLD T *
    allocate_back_slow(std::size_t const size) {
        const auto nb_item = _end - _begin;
        const auto half    = _capacity / 2;
        if (_begin > half && size < half) {
            reorder();
            _end += size;
            return _data + nb_item;
        } else {
            std::size_t factor       = _factor; // the pipe's once the memory is there: a refused growth asks for no more next time
            std::size_t new_capacity = 0;       // from the null state (moved from, any copy) the first growth is _SIZE (QB-1248)
            do {
                if (unlikely(factor >= (std::size_t{1} << (sizeof(std::size_t) * 4))))
                    throw std::bad_alloc();
                factor <<= (new_capacity != 0u || _capacity != 0u) ? 1u : 0u; // it was 2 * _SIZE: doubled before the first step
                new_capacity = factor * _SIZE;
            } while (new_capacity > nb_item && new_capacity - nb_item < size);

            if (unlikely(new_capacity <= nb_item || nb_item + size > new_capacity))
                throw std::bad_alloc();

            const auto new_data = base_type::allocate(new_capacity);
            if (nb_item > 0)
                std::memcpy(new_data, _data + _begin, nb_item * sizeof(T));
            if (_capacity)
                base_type::deallocate(_data, _capacity);

            _begin    = 0;
            _end      = nb_item + size;
            _capacity = new_capacity;
            _factor   = factor;
            _data     = new_data;
        }
        return _data + nb_item;
    }

public:
    /**
     * @brief `allocate_back(size)` for a copy whose SOURCE may lie inside this pipe (Huly QB-277).
     *
     * A slow-path `allocate_back` compacts the live elements to the front (`reorder()`) or moves them
     * to a new allocation and frees the old one: a source pointing into the live range
     * `[begin(), end())` -- a view of the pipe appended to itself -- then reads shifted or freed
     * memory. This overload re-points `source` at the same live element after the move.
     *
     * @param size   Number of elements to allocate.
     * @param source In: where the elements to copy are. Out: where they are now, re-based onto the
     *               compacted or reallocated storage when it pointed into the live range and the
     *               call had to reorder or grow; untouched otherwise.
     * @return Pointer to the allocated space, as `allocate_back(size)`.
     * @details The fast path is `allocate_back`'s own: with room after the last element nothing
     *          moves, and the destination lies past every live element, so a source inside the pipe
     *          stays valid and never overlaps it. Only the slow path pays the range test.
     */
    inline T *
    allocate_back_from(std::size_t const size, T const *&source) {
        if (likely(size <= _capacity - _end && _end <= _capacity)) {
            const auto save_index = _end;
            _end += size;
            return _data + save_index;
        }
        // std::less: the one comparison of unrelated pointers the language defines as a total order.
        const std::less<T const *> before;
        const bool                 inside = !before(source, _data + _begin) && before(source, _data + _end);
        const auto                 offset = inside ? static_cast<std::size_t>(source - (_data + _begin)) : 0u;
        T *const                   space  = allocate_back(size);
        if (inside)
            source = _data + _begin + offset;
        return space;
    }

    /**
     * @brief `allocate(size)` for a copy whose SOURCE may lie inside this pipe: `allocate_back_from`'s
     *        guarantee for the front-or-back allocation (Huly QB-277).
     */
    inline T *
    allocate_from(std::size_t const size, T const *&source) {
        if (_begin >= size + 1 && (_begin - size - 1) < _end) {
            _begin -= size; // room before the live elements: nothing moves
            _flag_front = true;
            return _data + _begin;
        }
        _flag_front = false;
        return allocate_back_from(size, source);
    }

    /**
     * @brief Allocates and constructs an object of type U at the end of the buffer
     *
     * @tparam U Type of object to construct
     * @tparam _Init Types of arguments for construction
     * @param init Arguments for construction
     * @return Reference to the constructed object
     */
    template <typename U, typename... _Init>
    inline U &
    allocate_back(_Init &&...init) {
        constexpr std::size_t BUCKET_SIZE = getItemSize<U, T>();
        return *(new (reinterpret_cast<U *>(allocate_back(BUCKET_SIZE))) U(std::forward<_Init>(init)...));
    }

    /**
     * @brief Allocates space with a custom size and constructs an object
     *
     * @tparam U Type of object to construct
     * @tparam _Init Types of arguments for construction
     * @param size Additional size to allocate after the object
     * @param init Arguments for construction
     * @return Reference to the constructed object
     */
    template <typename U, typename... _Init>
    inline U &
    allocate_size(std::size_t const size, _Init &&...init) {
        constexpr std::size_t BUCKET_SIZE = getItemSize<U, T>();
        return *(new (reinterpret_cast<U *>(allocate_back(size + BUCKET_SIZE))) U(std::forward<_Init>(init)...));
    }

    /**
     * @brief Allocates space at the beginning or end of the buffer
     *
     * Chooses the location based on available space
     *
     * @param size Number of elements to allocate
     * @return Pointer to the beginning of the allocated space
     */
    inline auto
    allocate(std::size_t const size) {
        if (_begin >= size + 1 && (_begin - size - 1) < _end) {
            _begin -= size;
            _flag_front = true;
            return _data + _begin;
        }
        _flag_front = false;
        return allocate_back(size);
    }

    /**
     * @brief Allocates space and constructs an object
     *
     * @tparam U Type of object to construct
     * @tparam _Init Types of arguments for construction
     * @param init Arguments for construction
     * @return Reference to the constructed object
     */
    template <typename U, typename... _Init>
    inline U &
    allocate(_Init &&...init) {
        constexpr std::size_t BUCKET_SIZE = getItemSize<U, T>();
        return *(new (reinterpret_cast<U *>(allocate(BUCKET_SIZE))) U(std::forward<_Init>(init)...));
    }

    /**
     * @brief Copies an object to the end of the buffer
     *
     * @tparam U Type of object to copy
     * @param data Object to copy
     * @return Reference to the copy of the object
     */
    template <typename U>
    inline U &
    recycle_back(U const &data) {
        constexpr std::size_t BUCKET_SIZE = getItemSize<U, T>();
        // `data` may be an element of this very pipe: read it where it is AFTER the allocation.
        auto    *source = reinterpret_cast<T const *>(std::addressof(data));
        T *const space  = allocate_back_from(BUCKET_SIZE, source);
        return *reinterpret_cast<U *>(std::memcpy(space, source, sizeof(U)));
    }

    /**
     * @brief Copies data to the end of the buffer
     *
     * @tparam U Type of data to copy
     * @param data Data to copy
     * @param size Number of elements to copy
     * @return Reference to the copy of the data
     */
    template <typename U>
    inline U &
    recycle_back(U const &data, std::size_t const size) {
        auto    *source = reinterpret_cast<T const *>(std::addressof(data));
        T *const space  = allocate_back_from(size, source);
        return *reinterpret_cast<U *>(std::memcpy(space, source, size * sizeof(T)));
    }

    /**
     * @brief Copies an object to the beginning or end of the buffer
     *
     * @tparam U Type of object to copy
     * @param data Object to copy
     * @return Reference to the copy of the object
     */
    template <typename U>
    inline U &
    recycle(U const &data) {
        constexpr std::size_t BUCKET_SIZE = getItemSize<U, T>();
        auto                 *source      = reinterpret_cast<T const *>(std::addressof(data));
        T *const              space       = allocate_from(BUCKET_SIZE, source);
        return *reinterpret_cast<U *>(std::memcpy(space, source, sizeof(U)));
    }

    /**
     * @brief Copies data to the beginning or end of the buffer
     *
     * @tparam U Type of data to copy
     * @param data Data to copy
     * @param size Number of elements to copy
     * @return Reference to the copy of the data
     */
    template <typename U>
    inline U &
    recycle(U const &data, std::size_t const size) {
        auto    *source = reinterpret_cast<T const *>(std::addressof(data));
        T *const space  = allocate_from(size, source);
        return *reinterpret_cast<U *>(std::memcpy(space, source, size * sizeof(T)));
    }

    /**
     * @brief Reorganizes the buffer to consolidate free space
     *
     * Moves data to the beginning of the buffer
     */
    inline void
    reorder() noexcept {
        if (!_begin)
            return;
        const auto nb_item = _end - _begin;
        std::memmove(_data, _data + _begin, nb_item * sizeof(T));
        _begin = 0;
        _end   = nb_item;
    }

    /**
     * @brief Flushes the buffer (synchronization operation, no-op in this class)
     */
    inline void
    flush() const noexcept {}

    /**
     * @brief Reserves space in the buffer
     *
     * Allocates space without marking it as used
     *
     * @param size Number of elements to reserve
     */
    void
    reserve(std::size_t const size) {
        allocate_back(size);
        free_back(size);
    }
};

/**
 * @class pipe
 * @brief Extensible buffer optimized for performance
 *
 * Implements an extensible buffer aligned on cache lines
 * for optimal performance in multithreaded contexts.
 *
 * @tparam T Type of elements stored in the buffer
 */
template <typename T>
class QB_LOCKFREE_CACHELINE_ALIGNMENT pipe : public base_pipe<T> {
public:
    /**
     * @brief Swaps content with another buffer
     *
     * @param rhs Other buffer for the swap
     */
    inline void
    swap(pipe &rhs) noexcept {
        // This byte-swaps exactly one CacheLine. It is only correct while the
        // whole pipe object (all base_pipe members) fits within that cache line;
        // if a future member pushed sizeof(pipe) past it, only the first cache
        // line would be swapped, leaving `_data` half-exchanged (double-free /
        // leak). Guard the invariant at compile time.
        static_assert(sizeof(pipe) <= sizeof(CacheLine), "pipe<T>::swap byte-swaps a single CacheLine; the pipe "
                                                         "object must fit within one cache line");
        std::swap(*reinterpret_cast<CacheLine *>(this), *reinterpret_cast<CacheLine *>(&rhs));
    }

    /**
     * @brief Adds elements from an iterator range
     *
     * @tparam _It Iterator type
     * @param begin Begin iterator
     * @param end End iterator
     * @return Reference to this buffer
     */
    template <typename _It>
    pipe &
    put(_It begin, _It const &end) {
        const auto count = static_cast<std::size_t>(end - begin);
        if constexpr (std::contiguous_iterator<_It> && !std::is_pointer_v<_It>) // the range of its two pointers (Huly QB-1284)
            return put(std::to_address(begin), std::to_address(begin) + count);
        if constexpr (std::is_convertible_v<_It, T const *>) {
            // A pointer range may be a range of this pipe: read it where it is after the allocation.
            T const *source = begin;
            T *const out    = this->allocate_back_from(count, source);
            for (std::size_t i = 0; i < count; ++i)
                out[i] = source[i];
        } else {
            auto out = this->allocate_back(count);
            while (begin != end) {
                *out = *begin;
                ++out;
                ++begin;
            }
        }
        return *this;
    }

    /**
     * @brief Adds elements from an array
     *
     * @param data Pointer to the data (may point into this pipe: the copy reads it after the
     *             allocation, Huly QB-277)
     * @param size Number of elements
     * @return Reference to this buffer
     */
    pipe &
    put(T const *data, std::size_t const size) {
        T *const space = this->allocate_back_from(size, data);
        memcpy(space, data, size * sizeof(T));
        return *this;
    }

    /**
     * @brief Adds an element to the buffer (operator <<)
     *
     * @tparam U Type of element to add
     * @param rhs Element to add
     * @return Reference to this buffer
     */
    template <typename U>
    pipe &
    operator<<(U &&rhs) {
        this->template allocate_back<U>(std::forward<U>(rhs));
        return *this;
    }
};

/**
 * @class pipe<char>
 * @brief Specialization of the extensible buffer for characters
 *
 * Adds functionality specific to text manipulation.
 */
template <>
class pipe<char> : public base_pipe<char> {
public:
    pipe()                            = default;
    pipe(pipe const &)                = default;
    pipe(pipe &&) noexcept            = default;
    pipe &operator=(pipe const &)     = default;
    pipe &operator=(pipe &&) noexcept = default;

    /**
     * @brief Adds a value converted to text
     *
     * @tparam U Type of the value
     * @param rhs Value to convert and add
     * @return Reference to this buffer
     */
    template <typename U>
    pipe &
    put(U &rhs) {
        return put(static_cast<const U &>(rhs));
    }

    /**
     * @brief Adds a constant value converted to text
     *
     * @tparam U Type of the value
     * @param rhs Value to convert and add
     * @return Reference to this buffer
     */
    template <typename U>
    pipe &
    put(const U &rhs) {
        if constexpr (std::is_same_v<U, char>) {
            return put(static_cast<char>(rhs)); // a template-id call (`put<char>(c)`): the inline overload
        } else if constexpr (std::is_convertible_v<const U &, std::string_view>) {
            return put(std::string_view(rhs)); // likewise `put<std::string>(s)` / `put<std::string_view>(sv)`
        } else if constexpr (std::is_integral_v<U> && !std::is_same_v<U, bool>) {
            // Formatted in place: `std::to_string` builds a std::string (reserve, format, copy, destroy)
            // for a number that fits a 21-byte buffer -- every length, count and status written to a pipe.
            char buf[std::numeric_limits<U>::digits10 + 3];
            const auto [end, ec] = std::to_chars(buf, buf + sizeof(buf), rhs);
            (void) ec; // an integral value always fits digits10 + 1 digits and a sign
            const auto size = static_cast<std::size_t>(end - buf);
            std::memcpy(allocate_back(size), buf, size);
            return *this;
        } else {
            return put(std::to_string(rhs));
        }
    }

    /// One character, written in place: the fast path of `allocate_back` and a store, inlined where the
    /// serializer writes it (a non-template overload: it wins over the generic `put` on an exact match).
    pipe &
    put(char const c) {
        *allocate_back(1) = c;
        return *this;
    }

    /// A view, which may be a view of this very pipe: read where it is after the allocation (Huly QB-277).
    pipe &
    put(std::string_view const sv) {
        if (const auto size = sv.size()) {
            const char *source = sv.data();
            char *const space  = allocate_back_from(size, source);
            std::memcpy(space, source, size);
        }
        return *this;
    }

    /// A string owns its storage and cannot alias the pipe: the plain fast path.
    pipe &
    put(std::string const &str) {
        if (const auto size = str.size())
            std::memcpy(allocate_back(size), str.data(), size);
        return *this;
    }

    /**
     * @brief Adds a literal string
     *
     * @tparam _Size Size of the string
     * @param str String to add
     * @return Reference to this buffer
     */
    template <std::size_t _Size>
    pipe &
    put(const char (&str)[_Size]) {
        memcpy(allocate_back(_Size - 1), str, _Size - 1);
        return *this;
    }

    /**
     * @brief Adds a QB string
     *
     * @tparam _Size Size of the string
     * @param str String to add
     * @return Reference to this buffer
     */
    template <std::size_t _Size>
    pipe &
    put(const qb::string<_Size> &str) {
        memcpy(allocate_back(str.size()), str.c_str(), str.size());
        return *this;
    }

    /**
     * @brief Adds a vector of elements
     *
     * @tparam T Type of elements in the vector
     * @param vec Vector to add
     * @return Reference to this buffer
     */
    template <typename T>
    pipe &
    put(std::vector<T> const &vec) {
        static_assert(sizeof(T) == 1, "pipe<char>::put(std::vector<T>) copies vec.size() BYTES; "
                                      "for multi-byte element types this silently truncates the "
                                      "data. Use put(reinterpret_cast<const char*>(vec.data()), "
                                      "vec.size() * sizeof(T)) explicitly instead.");
        memcpy(allocate_back(vec.size()), reinterpret_cast<const char *>(vec.data()), vec.size());
        return *this;
    }

    /**
     * @brief Adds a static array of elements
     *
     * @tparam T Type of elements in the array
     * @tparam _Size Size of the array
     * @param arr Array to add
     * @return Reference to this buffer
     */
    template <typename T, std::size_t _Size>
    pipe &
    put(std::array<T, _Size> const &arr) {
        static_assert(sizeof(T) == 1, "pipe<char>::put(std::array<T,N>) copies N BYTES; for "
                                      "multi-byte element types this silently truncates the "
                                      "data. Use put(reinterpret_cast<const char*>(arr.data()), "
                                      "N * sizeof(T)) explicitly instead.");
        memcpy(allocate_back(arr.size()), reinterpret_cast<const char *>(arr.data()), arr.size());
        return *this;
    }

    /**
     * @brief Adds elements from an iterator range
     *
     * @tparam _It Iterator type
     * @param begin Begin iterator
     * @param end End iterator
     * @return Reference to this buffer
     */
    template <typename _It>
    pipe &
    put(_It begin, _It const &end) {
        const auto count = static_cast<std::size_t>(end - begin);
        if constexpr (std::contiguous_iterator<_It> && !std::is_pointer_v<_It>) // the range of its two pointers (Huly QB-1284)
            return put(std::to_address(begin), std::to_address(begin) + count);
        if constexpr (std::is_convertible_v<_It, char const *>) {
            // A pointer range may be a range of this pipe: read it where it is after the allocation.
            char const *source = begin;
            char *const out    = allocate_back_from(count, source);
            if (count)
                std::memcpy(out, source, count);
        } else {
            auto out = allocate_back(count);
            while (begin != end) {
                *out = *begin;
                ++out;
                ++begin;
            }
        }
        return *this;
    }

    /**
     * @brief Adds a value to the buffer (operator <<)
     *
     * @tparam U Type of the value
     * @param rhs Value to add
     * @return Reference to this buffer
     */
    template <typename U>
    pipe &
    operator<<(const U &rhs) {
        return put(rhs);
    }

    /**
     * @brief Adds a reference to the buffer (operator <<)
     *
     * @tparam U Type of the value
     * @param rhs Reference to add
     * @return Reference to this buffer
     */
    template <typename U>
    pipe &
    operator<<(U &rhs) {
        return put(rhs);
    }

    /**
     * @brief Adds raw data to the buffer
     *
     * @param data Pointer to the data
     * @param size Size of the data
     * @return Reference to this buffer
     */
    pipe &put(char const *data, std::size_t size) noexcept;

    /**
     * @brief Writes raw data to the buffer
     *
     * @param data Pointer to the data
     * @param size Size of the data
     * @return Reference to this buffer
     */
    pipe &write(const char *data, std::size_t size) noexcept;

    /**
     * @brief Converts the content to std::string
     *
     * @return Copy of the content as std::string
     */
    std::string str() const noexcept;

    /**
     * @brief Creates a view of the content
     *
     * @return View of the content (without copying)
     */
    std::string_view view() const noexcept;
};

// Explicit specialization declarations (a char, a std::string and a std::string_view are written by the
// inline non-template overloads above, which win overload resolution on an exact match)
template <>
pipe<char> &pipe<char>::put<unsigned char>(const unsigned char &c);

template <>
pipe<char> &pipe<char>::put<const char *>(const char *const &c);

template <>
pipe<char> &pipe<char>::put<pipe<char>>(pipe<char> const &rhs);

namespace detail {

/*
 * The operand of the third `operator<<` below -- what converts to a `pipe<char>` BY VALUE --, named here once.
 *
 * It is the pipe itself, a `pipe<char> const &&`: the conversion 3.3.0's operator asked, with nothing of qb's between
 * the operand and the pipe, and a reference only a temporary binds to. With every compiler but one.
 *
 * cl (MSVC's own front end; clang-cl is not concerned) takes a `qb::json` for convertible to a pipe by value: with the
 * pipe itself as operand, `os << json` and `object << json` are ambiguous there (C2666), as they were in 3.3.0 with the
 * operator of that release. So for cl alone the operand is a class of pipe.h's, `built_pipe`, which what converts to a
 * pipe by value converts to and a json does not. What that costs, there only: a CONST object of a class whose
 * conversion function is an unconstrained template (`template <class T> operator T() const`) converts to `built_pipe`
 * by its own function as well as by `built_pipe`'s constructor, neither is the better one, and cl finds no operator for
 * it where 3.3.0 sent it; a name that is not const and a temporary of such a class are sent.
 */
#if defined(_MSC_VER) && !defined(__clang__)

/// A class with the member types every `nlohmann::basic_json` has. pipe.h does not see that library: its own trait is
/// out of reach here, and its classes are told by what they all declare.
template <typename T>
concept has_the_members_of_a_json = requires {
    typename T::value_t;
    typename T::json_pointer;
    typename T::binary_t;
    typename T::object_t;
    typename T::array_t;
    typename T::number_float_t;
};

/**
 * @brief The pipe a class BUILDS when it converts to a `pipe<char>` by value, held for the time of one `operator<<`
 * @details Its operand is reached by this constructor, a user-defined conversion, so it ranks as the conversion it was
 *          for the operator of 3.3.0. The constructor takes the operand AS IT IS WRITTEN -- a forwarding reference: a
 *          name, a const name or a temporary each asks its own conversion function, const or not, `&&`-qualified or
 *          not --, of a class or a union, asked in this order: it is not this class; it is complete where it is asked
 *          -- an incomplete class is asked nothing more --; it is no pipe and no class derived from one (the first
 *          operator's); it does not bind to a `pipe<char> const volatile &` (the second operator's); it has not the
 *          members of a `nlohmann::basic_json`; and it converts to a `pipe<char>`. Made of nothing, it holds an empty
 *          pipe: what `operator<<(stream, {})`, the operator called by its name, sent in 3.3.0.
 */
struct built_pipe {
    built_pipe() = default;

    template <typename T>
    requires((std::is_class_v<std::remove_cvref_t<T>> || std::is_union_v<std::remove_cvref_t<T>>)
             && !std::is_same_v<std::remove_cvref_t<T>, built_pipe> && qb::detail::complete_class<std::remove_cvref_t<T>>
             && !std::is_base_of_v<pipe<char>, std::remove_cvref_t<T>> && !std::is_convertible_v<T &&, pipe<char> const volatile &>
             && !has_the_members_of_a_json<std::remove_cvref_t<T>> && std::is_convertible_v<T &&, pipe<char>>)
    built_pipe(T &&from)
        : held(static_cast<pipe<char>>(std::forward<T>(from))) {}

    /// The octets of the pipe it holds, as a pipe gives them.
    [[nodiscard]] auto
    begin() const noexcept {
        return held.begin();
    }
    [[nodiscard]] auto
    size() const noexcept {
        return held.size();
    }

    pipe<char> held;
};

using built_operand = built_pipe const &;

#else

using built_operand = pipe<char> const &&;

#endif

} // namespace detail

} // namespace qb::allocator

/**
 * @brief Stream output operator for pipe<char>, and for a class derived from it
 * @details Until 3.3.0 ONE operator took a `pipe<char> const &`, and with it whatever converts to one: an operand ranked
 *          as the conversion it needs, so a program's own `operator<<` for its class, or for a nearer base, was
 *          preferred. But the compiler chose what converts: MSVC takes nlohmann's `qb::json` for convertible to a pipe,
 *          by a conversion that would BUILD one, and `object << j` on an async io object was ambiguous there (C2666)
 *          with the object's own `operator<<` (Huly QB-1284). THREE operators give each operand the rank it had, and
 *          leave that `qb::json` out. This one takes a `pipe<C> const &` with `C` DEDUCED, and `char`: a `pipe<char>`
 *          is an exact match, a class derived from it a derived-to-base conversion -- as a name or as a temporary --,
 *          and nothing else is deduced at all: no conversion function is considered, and a class that is incomplete
 *          where it is sent is asked nothing. Never an async io object's (its class is built on an async base of qb's,
 *          whatever member type `base_io_t` it declares or hides; a class incomplete where it is asked is none): its
 *          own `operator<<` publishes the pipe -- the same octets on a stream --, where this one, chosen for a const
 *          pipe that came first, published it as an expression of its own, and a datagram object's expression was
 *          split there; a non-const pipe was ambiguous between the two. An async io object, a pipe and the datagram a
 *          datagram object builds each refuse a class derived from the pipe, in the pipe's `put`, as an async io
 *          object and a pipe did in 3.3.0 (`*this << derived`, `*this << a << derived`, `pipe << derived` compiled
 *          there with no compiler): on the datagram this operator is a candidate, a conversion away, and the
 *          datagram's own, an exact match, is chosen by every compiler.
 */
template <typename stream, typename C>
requires(std::is_same_v<C, char> && !std::is_same_v<stream, qb::allocator::pipe<char>> && !qb::io::async::detail::puts_pipes_itself<stream>)
stream &
operator<<(stream &os, qb::allocator::pipe<C> const &p) {
    os << std::string_view(p.begin(), p.size());
    return os;
}

/**
 * @brief Stream output operator for what converts to a `pipe<char>` it holds
 * @details The operand is NOT deduced, so a conversion function reaches it and ranks as one: `std::ref(pipe)`,
 *          `std::cref(pipe)`, a class with an `operator pipe<char> const &()` or an `operator pipe<char> &()`, const or
 *          not, are sent as that pipe, and a program's own `operator<<` for the class, or for a base of it, is
 *          preferred, as in 3.3.0. The parameter is a `pipe<char> const volatile &` for what it REFUSES: no temporary
 *          binds to such a reference, so a conversion that builds a pipe does not reach this operator -- the shape MSVC
 *          reads a `qb::json` as; the third operator takes the classes that do build one. Nothing is volatile about the
 *          pipe it takes. Never into an async io object, a pipe, or the datagram a datagram object builds: each has an
 *          `operator<<` of its own, which refuses such an operand as in 3.3.0.
 */
template <typename stream>
requires(!std::is_same_v<stream, qb::allocator::pipe<char>>
         && !qb::io::async::detail::puts_pipes_itself<stream>)
stream &
operator<<(stream &os, qb::allocator::pipe<char> const volatile &p) {
    const auto &sent = const_cast<qb::allocator::pipe<char> const &>(p);
    os << std::string_view(sent.begin(), sent.size());
    return os;
}

/**
 * @brief Stream output operator for a class that converts to a `pipe<char>` by value
 * @details The third of what 3.3.0's one operator took: a class with an `operator pipe<char>()` -- const or not, of a
 *          temporary alone or not --, or a union with one, is sent as the pipe it builds: a conversion, so a program's
 *          own `operator<<` for the class, or for a base of it, is preferred as in 3.3.0. Its operand is
 *          `qb::allocator::detail::built_operand`: the pipe itself, by a reference only a temporary binds to, and for
 *          one compiler a class of pipe.h's (see there why, and what it costs). Never into an async io object, a pipe,
 *          or the datagram a datagram object builds.
 */
template <typename stream>
requires(!qb::io::async::detail::is_datagram_builder<std::remove_cv_t<stream>> && !std::is_same_v<stream, qb::allocator::pipe<char>>
         && !qb::io::async::detail::has_io_base<stream>)
stream &
operator<<(stream &os, qb::allocator::detail::built_operand p) {
    os << std::string_view(p.begin(), p.size());
    return os;
}

#endif // QB_PIPE_H
