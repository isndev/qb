//          Copyright Malte Skarupke 2017.
// Distributed under the Boost Software License, Version 1.0.
//    (See http://www.boost.org/LICENSE_1_0.txt)

#pragma once

// Determine pointer width. Checked in priority order: MSVC/Windows first,
// then GCC/Clang, so clang-cl (which sets both _WIN64 and __GNUC__) resolves
// to the Windows branch. Guards prevent redefinition warnings.
#if defined(_WIN64) || defined(__x86_64__) || defined(__ppc64__) || defined(__aarch64__) || defined(__arm64__) || defined(__LP64__) \
    || defined(_M_X64) || defined(_M_ARM64)
#ifndef ENV64BIT
#define ENV64BIT
#endif
#elif defined(_WIN32) || defined(__i386__) || defined(__arm__)
#ifndef ENV32BIT
#define ENV32BIT
#endif
#endif

#include <algorithm>
#include <bit> // qb local modification: std::bit_ceil, std::countr_zero in the hash policies (Huly QB-1284)
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits> // qb local modification: the factor's infinity (Huly QB-1284)
#include <string> // qb local modification: a string dies quietly (Huly QB-1284)
#include <new> // qb local modification: placement new + std::launder in empty_default_table()
#include <tuple> // qb local modification: std::forward_as_tuple for try_emplace (Huly QB-369)
#include <type_traits>
#include <utility>
#include <stdexcept>

#ifdef _MSC_VER
#define SKA_NOINLINE(...) __declspec(noinline) __VA_ARGS__
#else
#define SKA_NOINLINE(...) __VA_ARGS__ __attribute__((noinline))
#endif

// qb local modification (Huly QB-1284): the walk that empties a table is kept out of line under g++, and left to the
// compiler elsewhere. g++ 14 inlines it into every caller, and a caller that fills a table in a loop and drops it then
// keeps the loop's variables in registers a call clobbers: 3 instructions more an insertion (counted, x86-64, -O3).
// Out of line the walk costs its caller one call.
#if defined(__GNUC__) && !defined(__clang__)
#define SKA_EMPTYING_WALK(...) __VA_ARGS__ __attribute__((noinline))
#else
#define SKA_EMPTYING_WALK(...) __VA_ARGS__
#endif
// The walk's body is one function, inlined into the few shells that call it (clear()'s, the destructor's). Where a
// value's destructor may throw it stands in a try block: cl inlines no function that holds one, and says so (C4714).
#if defined(_MSC_VER) && !defined(__clang__)
#define SKA_EMPTYING_WALK_BODY(...) __forceinline __VA_ARGS__
#define SKA_EMPTYING_WALK_IN_A_TRY(...) __VA_ARGS__
#else
#define SKA_EMPTYING_WALK_BODY(...) __VA_ARGS__ __attribute__((always_inline))
#define SKA_EMPTYING_WALK_IN_A_TRY(...) SKA_EMPTYING_WALK_BODY(__VA_ARGS__)
#endif

// qb local modification (Huly QB-1284): is the destruction of a T sure to run no code of the program's? Yes for a type
// with no destructor, for std::string with its own allocator, and for a pair of such; no for anything else, which may
// well be sure of it. A table of values that die quietly is emptied without what a destructor that reaches its table
// needs, and pays nothing for it. This is the tables' own: a program does not specialise it.
namespace qb::detail {
template <typename T>
struct dies_quietly : std::is_trivially_destructible<T> {};
template <typename T>
struct dies_quietly<const T> : dies_quietly<T> {};
template <>
struct dies_quietly<std::string> : std::true_type {};
template <typename First, typename Second>
struct dies_quietly<std::pair<First, Second>> : std::bool_constant<dies_quietly<First>::value && dies_quietly<Second>::value> {};
template <typename T>
inline constexpr bool dies_quietly_v = dies_quietly<T>::value;
} // namespace qb::detail

namespace ska {
struct prime_number_hash_policy;
struct power_of_two_hash_policy;
struct fibonacci_hash_policy;

namespace detailv3 {
template <typename Result, typename Functor>
struct functor_storage : Functor {
    functor_storage() = default;
    functor_storage(const Functor &functor)
        : Functor(functor) {}
    template <typename... Args>
    Result
    operator()(Args &&...args) {
        return static_cast<Functor &>(*this)(std::forward<Args>(args)...);
    }
    template <typename... Args>
    Result
    operator()(Args &&...args) const {
        return static_cast<const Functor &>(*this)(std::forward<Args>(args)...);
    }
};
template <typename Result, typename... Args>
struct functor_storage<Result, Result (*)(Args...)> {
    typedef Result (*function_ptr)(Args...);
    function_ptr function;
    functor_storage(function_ptr function)
        : function(function) {}
    Result
    operator()(Args... args) const {
        return function(std::forward<Args>(args)...);
    }
    operator function_ptr &() {
        return function;
    }
    operator const function_ptr &() {
        return function;
    }
};
template <typename key_type, typename value_type, typename hasher>
struct KeyOrValueHasher : functor_storage<size_t, hasher> {
    typedef functor_storage<size_t, hasher> hasher_storage;
    KeyOrValueHasher() = default;
    KeyOrValueHasher(const hasher &hash)
        : hasher_storage(hash) {}
    size_t
    operator()(const key_type &key) {
        return static_cast<hasher_storage &>(*this)(key);
    }
    size_t
    operator()(const key_type &key) const {
        return static_cast<const hasher_storage &>(*this)(key);
    }
    size_t
    operator()(const value_type &value) {
        return static_cast<hasher_storage &>(*this)(value.first);
    }
    size_t
    operator()(const value_type &value) const {
        return static_cast<const hasher_storage &>(*this)(value.first);
    }
    template <typename F, typename S>
    size_t
    operator()(const std::pair<F, S> &value) {
        return static_cast<hasher_storage &>(*this)(value.first);
    }
    template <typename F, typename S>
    size_t
    operator()(const std::pair<F, S> &value) const {
        return static_cast<const hasher_storage &>(*this)(value.first);
    }
    // qb local modification: a TRANSPARENT hasher (one that declares `is_transparent`, as the
    // standard's heterogeneous lookup requires) also hashes a key of another type -- a
    // std::string_view against std::string keys -- for the heterogeneous find/count/contains/erase
    // the tables offer under that same condition. The key, value and pair forms above are exact
    // matches and keep handling what they handled; a hasher without `is_transparent` never
    // instantiates these.
    template <typename Q, typename H = hasher, typename = typename H::is_transparent,
              typename = std::enable_if_t<!std::is_same<Q, key_type>::value && !std::is_same<Q, value_type>::value>>
    size_t
    operator()(const Q &key) {
        return static_cast<hasher_storage &>(*this)(key);
    }
    template <typename Q, typename H = hasher, typename = typename H::is_transparent,
              typename = std::enable_if_t<!std::is_same<Q, key_type>::value && !std::is_same<Q, value_type>::value>>
    size_t
    operator()(const Q &key) const {
        return static_cast<const hasher_storage &>(*this)(key);
    }
};
template <typename key_type, typename value_type, typename key_equal>
struct KeyOrValueEquality : functor_storage<bool, key_equal> {
    typedef functor_storage<bool, key_equal> equality_storage;
    KeyOrValueEquality() = default;
    KeyOrValueEquality(const key_equal &equality)
        : equality_storage(equality) {}
    bool
    operator()(const key_type &lhs, const key_type &rhs) {
        return static_cast<equality_storage &>(*this)(lhs, rhs);
    }
    bool
    operator()(const key_type &lhs, const value_type &rhs) {
        return static_cast<equality_storage &>(*this)(lhs, rhs.first);
    }
    bool
    operator()(const value_type &lhs, const key_type &rhs) {
        return static_cast<equality_storage &>(*this)(lhs.first, rhs);
    }
    bool
    operator()(const value_type &lhs, const value_type &rhs) {
        return static_cast<equality_storage &>(*this)(lhs.first, rhs.first);
    }
    template <typename F, typename S>
    bool
    operator()(const key_type &lhs, const std::pair<F, S> &rhs) {
        return static_cast<equality_storage &>(*this)(lhs, rhs.first);
    }
    template <typename F, typename S>
    bool
    operator()(const std::pair<F, S> &lhs, const key_type &rhs) {
        return static_cast<equality_storage &>(*this)(lhs.first, rhs);
    }
    template <typename F, typename S>
    bool
    operator()(const value_type &lhs, const std::pair<F, S> &rhs) {
        return static_cast<equality_storage &>(*this)(lhs.first, rhs.first);
    }
    template <typename F, typename S>
    bool
    operator()(const std::pair<F, S> &lhs, const value_type &rhs) {
        return static_cast<equality_storage &>(*this)(lhs.first, rhs.first);
    }
    // qb local modification: a TRANSPARENT equality (`is_transparent`) compares a key of another
    // type with a stored value, for the heterogeneous lookups the tables offer under that
    // condition (see KeyOrValueHasher). The forms above are exact matches and are unchanged.
    template <typename Q, typename E = key_equal, typename = typename E::is_transparent,
              typename = std::enable_if_t<!std::is_same<Q, key_type>::value && !std::is_same<Q, value_type>::value>>
    bool
    operator()(const Q &lhs, const value_type &rhs) {
        return static_cast<equality_storage &>(*this)(lhs, rhs.first);
    }
    template <typename Q, typename E = key_equal, typename = typename E::is_transparent,
              typename = std::enable_if_t<!std::is_same<Q, key_type>::value && !std::is_same<Q, value_type>::value>>
    bool
    operator()(const value_type &lhs, const Q &rhs) {
        return static_cast<equality_storage &>(*this)(lhs.first, rhs);
    }
    template <typename FL, typename SL, typename FR, typename SR>
    bool
    operator()(const std::pair<FL, SL> &lhs, const std::pair<FR, SR> &rhs) {
        return static_cast<equality_storage &>(*this)(lhs.first, rhs.first);
    }
};
static constexpr int8_t min_lookups = 4;
template <typename T>
struct sherwood_v3_entry {
    sherwood_v3_entry() {}
    sherwood_v3_entry(int8_t distance_from_desired)
        : distance_from_desired(distance_from_desired) {}
    ~sherwood_v3_entry() {}
    // qb local modification: same ABI defect as sherwood_v10_entry::empty_pointer()
    // in unordered_map.hpp -- read the long note there first; this is the short version.
    //
    // Upstream wrote `static sherwood_v3_entry result[min_lookups]`. When T carries
    // libstdc++'s cxx11 ABI tag (any std::string in the key or value), clang appends
    // `B5cxx11` to the mangled name of that function-local static and gcc does not, so
    // the sentinel does not merge across a clang-built library and a gcc-built
    // consumer. An empty table created on one side and destroyed on the other then
    // failed the `begin != empty_default_table()` test deallocate_data() made, took the
    // free branch, and called the allocator on static storage.
    //
    // The tag clang appends comes from the STATIC'S OWN TYPE, so the cure is to give
    // the static a type that carries no tag. Raw bytes plus placement new does that:
    // `unsigned char[N]` and `const bool` are tag-free, and both compilers then emit
    // byte-identical symbols (verified, clang-19 vs gcc-14.2 on Debian 13/aarch64).
    //
    // Why not the simpler cure used for v10 -- hoisting it to a static data member?
    // Because that one is constant-initialized there and this one is NOT: sherwood_v3_entry
    // has user-provided constructors, so as a static data member the array lands in
    // .bss with an .init_array entry (measured on both compilers), i.e. UNORDERED
    // dynamic initialization. A static-duration table read during another translation
    // unit's dynamic initialization would then see a zeroed sentinel, where
    // distance_from_desired == 0 makes has_value() true for all four slots. That would
    // trade a cross-compiler bug for a static-initialization-order bug. A function-local
    // static is initialized on first use and has no such window, so it is kept.
    //
    // Behaviour is identical to upstream: the first three slots get the default
    // constructor (distance_from_desired = -1, union left alone) and the last gets
    // special_end_value, exactly as `{{}, {}, {}, {special_end_value}}` did. The array's
    // destructor is not registered at exit, which is not a change in effect either --
    // ~sherwood_v3_entry() is empty and deliberately does not touch the union.
    static sherwood_v3_entry *
    empty_default_table() {
        alignas(sherwood_v3_entry) static unsigned char storage[sizeof(sherwood_v3_entry) * min_lookups];
        static const bool                               initialized = [] {
            auto *table = reinterpret_cast<sherwood_v3_entry *>(storage);
            for (int8_t i = 0; i < min_lookups - 1; ++i)
                ::new (static_cast<void *>(table + i)) sherwood_v3_entry();
            ::new (static_cast<void *>(table + min_lookups - 1)) sherwood_v3_entry(special_end_value);
            return true;
        }();
        (void) initialized;
        return std::launder(reinterpret_cast<sherwood_v3_entry *>(storage));
    }

    bool
    has_value() const {
        return distance_from_desired >= 0;
    }
    bool
    is_empty() const {
        return distance_from_desired < 0;
    }
    bool
    is_at_desired_position() const {
        return distance_from_desired <= 0;
    }
    template <typename... Args>
    void
    emplace(int8_t distance, Args &&...args) {
        new (std::addressof(value)) T(std::forward<Args>(args)...);
        distance_from_desired = distance;
    }

    void
    destroy_value() {
        value.~T();
        distance_from_desired = -1;
    }

    int8_t                  distance_from_desired = -1;
    static constexpr int8_t special_end_value     = 0;
    union {
        T value;
    };
};

inline int8_t
log2(size_t value) {
#if defined(ENV64BIT)
    static constexpr int8_t table[64] = {63, 0,  58, 1,  59, 47, 53, 2,  60, 39, 48, 27, 54, 33, 42, 3,  61, 51, 37, 40, 49, 18,
                                         28, 20, 55, 30, 34, 11, 43, 14, 22, 4,  62, 57, 46, 52, 38, 26, 32, 41, 50, 36, 17, 19,
                                         29, 10, 13, 21, 56, 45, 25, 31, 35, 16, 9,  12, 44, 24, 15, 8,  23, 7,  6,  5};
    value |= value >> 1;
    value |= value >> 2;
    value |= value >> 4;
    value |= value >> 8;
    value |= value >> 16;
    value |= value >> 32;
    return table[((value - (value >> 1)) * 0x07EDD5E59A4E28C2ull) >> 58];
#elif defined(ENV32BIT)
    static constexpr int8_t table[32] = {0, 9,  1,  10, 13, 21, 2,  29, 11, 14, 16, 18, 22, 25, 3, 30,
                                         8, 12, 20, 28, 15, 17, 24, 7,  19, 27, 23, 6,  26, 5,  4, 31};
    value |= value >> 1;
    value |= value >> 2;
    value |= value >> 4;
    value |= value >> 8;
    value |= value >> 16;
    return table[(value * 0x07C4ACDDu) >> 27];
#else
#error "ska::flat_hash_map: unable to determine pointer width. " \
           "Define ENV64BIT or ENV32BIT before including this header."
#endif
}

template <typename T, bool>
struct AssignIfTrue {
    void
    operator()(T &lhs, const T &rhs) {
        lhs = rhs;
    }
    void
    operator()(T &lhs, T &&rhs) {
        lhs = std::move(rhs);
    }
};
template <typename T>
struct AssignIfTrue<T, false> {
    void
    operator()(T &, const T &) {}
    void
    operator()(T &, T &&) {}
};

// qb local modification (Huly QB-1284): counted from the leading zeros, not smeared down bit by bit. Past the greatest
// power of two the answer is 0, as upstream's; no policy asks it that.
inline constexpr size_t greatest_power_of_two = ~(~size_t(0) >> 1);
inline size_t
next_power_of_two(size_t i) {
    return i > greatest_power_of_two ? 0 : std::bit_ceil(i);
}

// qb local modification (Huly QB-1284): what the two tables make of a maximum load factor, whatever number it is. The
// magnitude is what a table keeps, and a NaN, which no insertion ever found exceeded, as infinity.
inline float
usable_load_factor(float given) {
    return std::isnan(given) ? std::numeric_limits<float>::infinity() : std::fabs(given);
}

// The slots `count` entries need under `factor`. A quotient that no size_t holds -- a factor of 0 or near it, a count out
// of reach -- was converted all the same, and read 0 on one compiler, 2^63 on another. It is 0 here: rehash() and
// reserve() go on without it. An insertion that grows a table cannot -- no array would do, and it would double the
// table's for ever --: it asks for 2^63 slots, which no allocation gives.
template <bool Growing = false>
size_t
slots_needed(size_t count, double factor) {
    constexpr auto reach = static_cast<double>(greatest_power_of_two); // half of what a size_t holds
    const double   slots = std::ceil(count / factor);
    if (slots < reach) [[likely]]
        return static_cast<size_t>(static_cast<ptrdiff_t>(slots));
    if constexpr (Growing)
        return greatest_power_of_two;
    else
        return slots < 2 * reach ? static_cast<size_t>(slots) : 0;
}

// For an insertion: `slots` becomes the first size of `policy`'s, of those it makes of `slots` doubled again and again,
// that holds `count` entries under `factor`, or 2^63 where none does. An array taken at each step would end at the same
// size. The answer is what `policy` is to commit to.
template <typename Policy>
SKA_NOINLINE(auto)
size_with_room(Policy &policy, size_t &slots, size_t count, double factor) {
    auto index = policy.next_size_over(slots);
    while (static_cast<double>(count) > static_cast<double>(slots) * factor && slots < greatest_power_of_two) {
        slots = slots > greatest_power_of_two / 2 ? greatest_power_of_two : 2 * slots;
        index = policy.next_size_over(slots);
    }
    return index;
}

template <typename...>
using void_t = void;

template <typename T, typename = void>
struct HashPolicySelector {
    typedef fibonacci_hash_policy type;
};
template <typename T>
struct HashPolicySelector<T, void_t<typename T::hash_policy>> {
    typedef typename T::hash_policy type;
};

template <typename T, typename FindKey, typename ArgumentHash, typename Hasher, typename ArgumentEqual, typename Equal, typename ArgumentAlloc,
          typename EntryAlloc>
class sherwood_v3_table
    : private EntryAlloc
    , private Hasher
    , private Equal {
    using Entry           = detailv3::sherwood_v3_entry<T>;
    using AllocatorTraits = std::allocator_traits<EntryAlloc>;
    using EntryPointer    = typename AllocatorTraits::pointer;
    struct convertible_to_iterator;

public:
    using value_type      = T;
    using size_type       = size_t;
    using difference_type = std::ptrdiff_t;
    using hasher          = ArgumentHash;
    using key_equal       = ArgumentEqual;
    using allocator_type  = EntryAlloc;
    using reference       = value_type &;
    using const_reference = const value_type &;
    using pointer         = value_type *;
    using const_pointer   = const value_type *;

    sherwood_v3_table() {}
    explicit sherwood_v3_table(size_type bucket_count, const ArgumentHash &hash = ArgumentHash(), const ArgumentEqual &equal = ArgumentEqual(),
                               const ArgumentAlloc &alloc = ArgumentAlloc())
        : EntryAlloc(alloc)
        , Hasher(hash)
        , Equal(equal) {
        rehash(bucket_count);
    }
    sherwood_v3_table(size_type bucket_count, const ArgumentAlloc &alloc)
        : sherwood_v3_table(bucket_count, ArgumentHash(), ArgumentEqual(), alloc) {}
    sherwood_v3_table(size_type bucket_count, const ArgumentHash &hash, const ArgumentAlloc &alloc)
        : sherwood_v3_table(bucket_count, hash, ArgumentEqual(), alloc) {}
    explicit sherwood_v3_table(const ArgumentAlloc &alloc)
        : EntryAlloc(alloc) {}
    template <typename It>
    sherwood_v3_table(It first, It last, size_type bucket_count = 0, const ArgumentHash &hash = ArgumentHash(),
                      const ArgumentEqual &equal = ArgumentEqual(), const ArgumentAlloc &alloc = ArgumentAlloc())
        : sherwood_v3_table(bucket_count, hash, equal, alloc) {
        insert(first, last);
    }
    template <typename It>
    sherwood_v3_table(It first, It last, size_type bucket_count, const ArgumentAlloc &alloc)
        : sherwood_v3_table(first, last, bucket_count, ArgumentHash(), ArgumentEqual(), alloc) {}
    template <typename It>
    sherwood_v3_table(It first, It last, size_type bucket_count, const ArgumentHash &hash, const ArgumentAlloc &alloc)
        : sherwood_v3_table(first, last, bucket_count, hash, ArgumentEqual(), alloc) {}
    sherwood_v3_table(std::initializer_list<T> il, size_type bucket_count = 0, const ArgumentHash &hash = ArgumentHash(),
                      const ArgumentEqual &equal = ArgumentEqual(), const ArgumentAlloc &alloc = ArgumentAlloc())
        : sherwood_v3_table(bucket_count, hash, equal, alloc) {
        if (bucket_count == 0)
            rehash(il.size());
        insert(il.begin(), il.end());
    }
    sherwood_v3_table(std::initializer_list<T> il, size_type bucket_count, const ArgumentAlloc &alloc)
        : sherwood_v3_table(il, bucket_count, ArgumentHash(), ArgumentEqual(), alloc) {}
    sherwood_v3_table(std::initializer_list<T> il, size_type bucket_count, const ArgumentHash &hash, const ArgumentAlloc &alloc)
        : sherwood_v3_table(il, bucket_count, hash, ArgumentEqual(), alloc) {}
    sherwood_v3_table(const sherwood_v3_table &other)
        : sherwood_v3_table(other, AllocatorTraits::select_on_container_copy_construction(other.get_allocator())) {}
    sherwood_v3_table(const sherwood_v3_table &other, const ArgumentAlloc &alloc)
        : EntryAlloc(alloc)
        , Hasher(other)
        , Equal(other)
        , _max_load_factor(other._max_load_factor) {
        rehash_for_other_container(other);
        try {
            insert(other.begin(), other.end());
        } catch (...) {
            clear();
            deallocate_data(entries, num_slots_minus_one, max_lookups);
            throw;
        }
    }
    sherwood_v3_table(sherwood_v3_table &&other) noexcept
        : EntryAlloc(std::move(other))
        , Hasher(std::move(other))
        , Equal(std::move(other)) {
        swap_pointers(other);
    }
    // qb local modification (Huly QB-370): the storage is stolen only when `alloc` can free it. With
    // an unequal allocator the elements are moved one by one into storage `alloc` owns -- upstream
    // stole the pointers whatever the allocators, and `alloc` later freed storage another allocator
    // made. noexcept only when every allocator of the type is equal (std::allocator: the steal alone).
    sherwood_v3_table(sherwood_v3_table &&other, const ArgumentAlloc &alloc) noexcept(AllocatorTraits::is_always_equal::value)
        : EntryAlloc(alloc)
        , Hasher(std::move(other))
        , Equal(std::move(other)) {
        if constexpr (AllocatorTraits::is_always_equal::value) {
            swap_pointers(other);
        } else {
            if (static_cast<EntryAlloc &>(*this) == static_cast<EntryAlloc &>(other)) {
                swap_pointers(other);
                return;
            }
            _max_load_factor = other._max_load_factor;
            try {
                rehash_for_other_container(other);
                for (T &elem : other)
                    emplace(std::move(elem));
            } catch (...) {
                clear();
                deallocate_data(entries, num_slots_minus_one, max_lookups);
                throw;
            }
            other.clear();
        }
    }
    sherwood_v3_table &
    operator=(const sherwood_v3_table &other) {
        if (this == std::addressof(other))
            return *this;

        empty_out();
        if (AllocatorTraits::propagate_on_container_copy_assignment::value) {
            if (static_cast<EntryAlloc &>(*this) != static_cast<const EntryAlloc &>(other)) {
                reset_to_empty_state();
            }
            AssignIfTrue<EntryAlloc, AllocatorTraits::propagate_on_container_copy_assignment::value>()(*this, other);
        }
        _max_load_factor             = other._max_load_factor;
        static_cast<Hasher &>(*this) = other;
        static_cast<Equal &>(*this)  = other;
        rehash_for_other_container(other);
        insert(other.begin(), other.end());
        return *this;
    }
    // qb local modification (Huly QB-371): in the unequal-allocator branch the hasher and the equality
    // are installed BEFORE the elements are re-inserted -- upstream re-inserted with the OLD hasher and
    // installed the new one after, so every key sat in the slot of a hash the table no longer
    // computes. noexcept only when that branch cannot be taken: it allocates, and a bad_alloc there
    // was std::terminate.
    sherwood_v3_table &
    operator=(sherwood_v3_table &&other) noexcept(AllocatorTraits::propagate_on_container_move_assignment::value
                                                  || AllocatorTraits::is_always_equal::value) {
        if (this == std::addressof(other))
            return *this;
        else if (AllocatorTraits::propagate_on_container_move_assignment::value) {
            empty_out();
            reset_to_empty_state();
            AssignIfTrue<EntryAlloc, AllocatorTraits::propagate_on_container_move_assignment::value>()(*this, std::move(other));
            swap_pointers(other);
        } else if (static_cast<EntryAlloc &>(*this) == static_cast<EntryAlloc &>(other)) {
            swap_pointers(other);
        } else {
            empty_out();
            _max_load_factor             = other._max_load_factor;
            static_cast<Hasher &>(*this) = std::move(other);
            static_cast<Equal &>(*this)  = std::move(other);
            rehash_for_other_container(other);
            for (T &elem : other)
                emplace(std::move(elem));
            other.clear();
            return *this;
        }
        static_cast<Hasher &>(*this) = std::move(other);
        static_cast<Equal &>(*this)  = std::move(other);
        return *this;
    }
    // qb local modification (Huly QB-1284): the values die as in clear(), in turns: what a value's destructor inserted
    // dies in the next one. The slots are freed, never written to.
    ~sherwood_v3_table() {
        if constexpr (!qb::detail::dies_quietly_v<T>) {
            while (num_elements)
                let_values_go<true>();
        } else if constexpr (!std::is_trivially_destructible_v<T>) {
            if (num_elements)
                destroy_values<false>(entries, entries + static_cast<ptrdiff_t>(num_slots_minus_one + max_lookups));
        }
        deallocate_data(entries, num_slots_minus_one, max_lookups);
    }

    const allocator_type &
    get_allocator() const {
        return static_cast<const allocator_type &>(*this);
    }
    const ArgumentEqual &
    key_eq() const {
        return static_cast<const ArgumentEqual &>(*this);
    }
    const ArgumentHash &
    hash_function() const {
        return static_cast<const ArgumentHash &>(*this);
    }

    template <typename ValueType>
    struct templated_iterator {
        templated_iterator() = default;
        templated_iterator(EntryPointer current)
            : current(current) {}
        EntryPointer current = EntryPointer();

        using iterator_category = std::forward_iterator_tag;
        using value_type        = ValueType;
        using difference_type   = ptrdiff_t;
        using pointer           = ValueType *;
        using reference         = ValueType &;

        friend bool
        operator==(const templated_iterator &lhs, const templated_iterator &rhs) {
            return lhs.current == rhs.current;
        }
        friend bool
        operator!=(const templated_iterator &lhs, const templated_iterator &rhs) {
            return !(lhs == rhs);
        }

        templated_iterator &
        operator++() {
            do {
                ++current;
            } while (current->is_empty());
            return *this;
        }
        templated_iterator
        operator++(int) {
            templated_iterator copy(*this);
            ++*this;
            return copy;
        }

        ValueType &
        operator*() const {
            return current->value;
        }
        ValueType *
        operator->() const {
            return std::addressof(current->value);
        }

        operator templated_iterator<const value_type>() const {
            return {current};
        }
    };
    using iterator       = templated_iterator<value_type>;
    using const_iterator = templated_iterator<const value_type>;

    iterator
    begin() {
        if (!num_elements) // qb: an empty table is not scanned (Huly QB-1284): its slots stay after an erase
            return end();
        for (EntryPointer it = entries;; ++it) {
            if (it->has_value())
                return {it};
        }
    }
    const_iterator
    begin() const {
        if (!num_elements) // qb: as begin()
            return end();
        for (EntryPointer it = entries;; ++it) {
            if (it->has_value())
                return {it};
        }
    }
    const_iterator
    cbegin() const {
        return begin();
    }
    iterator
    end() {
        return {entries + static_cast<ptrdiff_t>(num_slots_minus_one + max_lookups)};
    }
    const_iterator
    end() const {
        return {entries + static_cast<ptrdiff_t>(num_slots_minus_one + max_lookups)};
    }
    const_iterator
    cend() const {
        return end();
    }

    iterator
    find(const FindKey &key) {
        size_t       index = hash_policy.index_for_hash(hash_object(key), num_slots_minus_one);
        EntryPointer it    = entries + ptrdiff_t(index);
        for (int8_t distance = 0; it->distance_from_desired >= distance; ++distance, ++it) {
            if (compares_equal(key, it->value))
                return {it};
        }
        return end();
    }
    const_iterator
    find(const FindKey &key) const {
        return const_cast<sherwood_v3_table *>(this)->find(key);
    }
    size_t
    count(const FindKey &key) const {
        return find(key) == end() ? 0 : 1;
    }
    // qb local modification: see the identical note in unordered_map.hpp. C++20 gave
    // every standard associative container a contains(), qb::unordered_flat_map /
    // qb::unordered_flat_set present as drop-ins, and upstream predates C++20.
    // Scoped exactly like count() above; no heterogeneous overload, because find()
    // has none.
    bool
    contains(const FindKey &key) const {
        return find(key) != end();
    }
    std::pair<iterator, iterator>
    equal_range(const FindKey &key) {
        iterator found = find(key);
        if (found == end())
            return {found, found};
        else
            return {found, std::next(found)};
    }
    std::pair<const_iterator, const_iterator>
    equal_range(const FindKey &key) const {
        const_iterator found = find(key);
        if (found == end())
            return {found, found};
        else
            return {found, std::next(found)};
    }

    template <typename Key, typename... Args>
    std::pair<iterator, bool>
    emplace(Key &&key, Args &&...args) {
        size_t       index                 = hash_policy.index_for_hash(hash_object(key), num_slots_minus_one);
        EntryPointer current_entry         = entries + ptrdiff_t(index);
        int8_t       distance_from_desired = 0;
        for (; current_entry->distance_from_desired >= distance_from_desired; ++current_entry, ++distance_from_desired) {
            if (compares_equal(key, current_entry->value))
                return {{current_entry}, false};
        }
        return emplace_new_key(distance_from_desired, current_entry, std::forward<Key>(key), std::forward<Args>(args)...);
    }

    // qb local modification (Huly QB-1284): a growth whose allocation is refused leaves every value in the table, and what
    // was given to the caller, but a key or a value given up (std::move) may be lost, as in 3.3.0, in three places: where
    // an entry pushed on by the new one finds no slot, in a second growth in a row, and in try_emplace().
    std::pair<iterator, bool>
    insert(const value_type &value) {
        return emplace(value);
    }
    std::pair<iterator, bool>
    insert(value_type &&value) {
        return emplace(std::move(value));
    }
    template <typename... Args>
    iterator
    emplace_hint(const_iterator, Args &&...args) {
        return emplace(std::forward<Args>(args)...).first;
    }
    iterator
    insert(const_iterator, const value_type &value) {
        return emplace(value).first;
    }
    iterator
    insert(const_iterator, value_type &&value) {
        return emplace(std::move(value)).first;
    }

    template <typename It>
    void
    insert(It begin, It end) {
        for (; begin != end; ++begin) {
            emplace(*begin);
        }
    }
    void
    insert(std::initializer_list<value_type> il) {
        insert(il.begin(), il.end());
    }

    // qb local modification (Huly QB-1284): the values move to the slots asked for whatever the factor is -- one so small
    // that no table is large enough refuses an insertion, not this --, and a factor that asks for no slot (infinity)
    // leaves them one: 3.3.0 dropped the slots with the values in them.
    void
    rehash(size_t num_buckets) {
        num_buckets = std::max(num_buckets, detailv3::slots_needed(num_elements, _max_load_factor));
        if (num_buckets == 0) {
            if (!num_elements) {
                reset_to_empty_state();
                return;
            }
            num_buckets = 1;
        }
        auto new_prime_index = hash_policy.next_size_over(num_buckets);
        if (num_buckets == bucket_count())
            return;
        struct given_back {
            float      &factor;
            const float own;
            ~given_back() {
                factor = own;
            }
        } const held{_max_load_factor, std::exchange(_max_load_factor, std::numeric_limits<float>::infinity())};
        move_to(new_slots(num_buckets, new_prime_index));
    }

    void
    reserve(size_t num_elements) {
        size_t required_buckets = num_buckets_for_reserve(num_elements);
        if (required_buckets > bucket_count())
            rehash(required_buckets);
    }

    // the return value is a type that can be converted to an iterator
    // the reason for doing this is that it's not free to find the
    // iterator pointing at the next element. if you care about the
    // next iterator, turn the return value into an iterator
    //
    // qb local modification (Huly QB-1284): a value whose destructor may run code of the program's (dies_quietly) is moved
    // out of its slot when its type moves without throwing, and dies last: its destructor finds the table whole, without
    // it and with the others. The position returned is valid only if that destructor did not change the table. A value of
    // a type whose move may throw dies in its slot, as in 3.3.0: its destructor must not reach the table. One whose move
    // leaves its destructor something to do -- a type with a destructor and no move constructor is copied -- must not
    // change the table there: the value left in the slot dies first, in the table.
    // (C4714, at /W4: cl does not inline take_out() here for a value whose destructor may throw -- a try block --, and a
    // program built /WX would stop at it. cl takes the state of the warning where the caller is defined.)
#if defined(_MSC_VER) && !defined(__clang__)
#pragma warning(push)
#pragma warning(disable : 4714)
#endif
    convertible_to_iterator
    erase(const_iterator to_erase) {
        if constexpr (leaves_its_slot_to_die()) {
            T dying(std::move(to_erase.current->value));
            take_out(to_erase.current);
            return {to_erase.current};
        } else {
            take_out(to_erase.current);
            return {to_erase.current};
        }
    }
#if defined(_MSC_VER) && !defined(__clang__)
#pragma warning(pop)
#endif

    // qb local modification (Huly QB-1284): a range of the whole table goes as clear() lets it. The values of any other,
    // when their destructor may run code of the program's, leave the table together before the first of them dies: that
    // destructor may search the table and walk it, it must not change it -- the range is slots. Values whose destructor may
    // throw leave one by one, as in erase(); those whose move may throw die in their slots, as in 3.3.0.
    iterator
    erase(const_iterator begin_it, const_iterator end_it) {
        if (begin_it == end_it)
            return {begin_it.current};
        if constexpr (!qb::detail::dies_quietly_v<T>) {
            if (end_it == end() && begin_it == begin()) {
                clear();
                return end();
            }
        }
        if constexpr (!std::is_nothrow_destructible_v<T>) {
            for (auto count = std::distance(begin_it, end_it); count; --count)
                begin_it = iterator(erase(begin_it));
            return {begin_it.current};
        } else if constexpr (!qb::detail::dies_quietly_v<T> && std::is_nothrow_swappable_v<T>) {
            return let_part_go(begin_it.current, end_it.current);
        } else {
            for (EntryPointer it = begin_it.current, end = end_it.current; it != end; ++it) {
                if (it->has_value()) {
                    it->destroy_value();
                    --num_elements;
                }
            }
            if (end_it == this->end())
                return this->end();
            const ptrdiff_t room = std::min(static_cast<ptrdiff_t>(end_it.current->distance_from_desired), end_it.current - begin_it.current);
            close_the_gap(end_it.current, room);
            return {end_it.current - room};
        }
    }

    size_t
    erase(const FindKey &key) {
        auto found = find(key);
        if (found == end())
            return 0;
        else {
            erase(found);
            return 1;
        }
    }

    // qb local modification (Huly QB-1284): whenever a value's destructor runs, size() is what a walk of the table visits
    // and what find() finds. In clear() that is NOTHING: the values leave the table all at once, before the first of them
    // dies -- its slots taken out, the table left as one that never held anything -- and die in the slots taken, these
    // ascending (3.3.0's order). (The node table still holds the entries its clear() has not reached.) A destructor may
    // search, walk, insert -- what it inserts stays --, erase, reserve, clear() again, swap, move or assign the table;
    // it must not end it. When the last value is gone the slots come back: the capacity is kept; a table that holds
    // entries by then keeps the slots they are in.
    // The destructor and the assignments empty the table the same way, in turns: what a destructor inserts dies in the
    // next one -- a value whose destructor always puts its own key back never lets them finish.
    // A destructor that throws out of clear() leaves the table whole, with the values it had not reached; a table that
    // took other content meanwhile keeps that, and the values not reached die first.
    // Values that die quietly (dies_quietly) run nobody's code: they die in the table's slots and the count is settled
    // once, as in 3.3.0.
    void
    clear() {
        if (!num_elements) // qb: nothing to destroy (Huly QB-1284)
            return;
        if constexpr (qb::detail::dies_quietly_v<T>) {
            destroy_values<true>(entries, entries + static_cast<ptrdiff_t>(num_slots_minus_one + max_lookups));
            num_elements = 0;
        } else {
            let_values_go<false>();
        }
    }

    void
    shrink_to_fit() {
        rehash_for_other_container(*this);
    }

    void
    swap(sherwood_v3_table &other) {
        using std::swap;
        swap_pointers(other);
        swap(static_cast<ArgumentHash &>(*this), static_cast<ArgumentHash &>(other));
        swap(static_cast<ArgumentEqual &>(*this), static_cast<ArgumentEqual &>(other));
        if (AllocatorTraits::propagate_on_container_swap::value)
            swap(static_cast<EntryAlloc &>(*this), static_cast<EntryAlloc &>(other));
    }

    size_t
    size() const {
        return num_elements;
    }
    size_t
    max_size() const {
        return (AllocatorTraits::max_size(*this)) / sizeof(Entry);
    }
    // qb local modification (Huly QB-1004): an empty table counts ONE bucket, the one bucket(key) names, as the node
    // table counts (unordered_map.hpp) and as libstdc++'s std::unordered_map does. It counted none while bucket(key)
    // answered 0 or 1 (fibonacci: shift 63 over the empty sentinel) -- a bucket past the table -- and the two qb
    // families disagreed on what an empty table holds.
    size_t
    bucket_count() const {
        return num_slots_minus_one + 1;
    }
    size_type
    max_bucket_count() const {
        return (AllocatorTraits::max_size(*this) - min_lookups) / sizeof(Entry);
    }
    size_t
    bucket(const FindKey &key) const {
        return num_slots_minus_one ? hash_policy.index_for_hash(hash_object(key), num_slots_minus_one) : 0;
    }
    float
    load_factor() const {
        size_t buckets = bucket_count();
        if (buckets)
            return static_cast<float>(num_elements) / bucket_count();
        else
            return 0;
    }
    void
    max_load_factor(float value) {
        _max_load_factor = detailv3::usable_load_factor(value);
    }
    float
    max_load_factor() const {
        return _max_load_factor;
    }

    bool
    empty() const {
        return num_elements == 0;
    }

private:
    EntryPointer                                    entries             = Entry::empty_default_table();
    size_t                                          num_slots_minus_one = 0;
    typename HashPolicySelector<ArgumentHash>::type hash_policy;
    int8_t                                          max_lookups      = detailv3::min_lookups - 1;
    float                                           _max_load_factor = 0.5f;
    size_t                                          num_elements     = 0;

    static int8_t
    compute_max_lookups(size_t num_buckets) {
        int8_t desired = detailv3::log2(num_buckets);
        return std::max(detailv3::min_lookups, desired);
    }

    size_t
    num_buckets_for_reserve(size_t num_elements) const {
        return detailv3::slots_needed(num_elements, std::min(0.5, static_cast<double>(_max_load_factor)));
    }
    void
    rehash_for_other_container(const sherwood_v3_table &other) {
        rehash(std::min(num_buckets_for_reserve(other.size()), other.bucket_count()));
    }

    void
    swap_pointers(sherwood_v3_table &other) {
        using std::swap;
        swap(hash_policy, other.hash_policy);
        swap(entries, other.entries);
        swap(num_slots_minus_one, other.num_slots_minus_one);
        swap(num_elements, other.num_elements);
        swap(max_lookups, other.max_lookups);
        swap(_max_load_factor, other._max_load_factor);
    }

    // qb local modification (Huly QB-1284): an insertion the table has to grow for. The key and the value given may be
    // references into this table, whose values a growth moves to other slots: they are read before it. And they may be
    // the caller's to give up: they are read once the larger slots are there. An allocation refused, or a constructor
    // that throws, leaves the table as it was.
    template <typename Key, typename... Args>
    SKA_NOINLINE(std::pair<iterator, bool>)
    emplace_and_grow(Key &&key, Args &&...args) {
        if (num_elements == 0) {
            move_to(larger_slots());
            return emplace(std::forward<Key>(key), std::forward<Args>(args)...);
        }
        const slots_taken larger = larger_slots();
        struct given_back_unless_taken {
            sherwood_v3_table &table;
            slots_taken const *slots;
            ~given_back_unless_taken() {
                if (slots)
                    table.deallocate_data(slots->first, slots->slots_minus_one, slots->lookups);
            }
        } held{*this, &larger};
        value_type to_insert(std::forward<Key>(key), std::forward<Args>(args)...);
        held.slots = nullptr;
        return emplace_in_larger(larger, to_insert, given_up<Key, Args...>(key), nullptr, nullptr);
    }
    // A whole value given up to the insertion goes back where it was when nothing is inserted: that is how a growth
    // stopped half-way has all its values again (move_to()).
    template <typename Key, typename... Args, typename Given>
    static value_type *
    given_up(Given &key) {
        if constexpr (sizeof...(Args) == 0 && std::is_same_v<Key, value_type>)
            return std::addressof(key);
        else
            return nullptr;
    }
    template <typename Key, typename... Args>
    SKA_NOINLINE(std::pair<iterator, bool>)
    emplace_new_key(int8_t distance_from_desired, EntryPointer current_entry, Key &&key, Args &&...args) {
        if (num_slots_minus_one == 0 || distance_from_desired == max_lookups
            || num_elements + 1 > (num_slots_minus_one + 1) * static_cast<double>(_max_load_factor)) [[unlikely]] {
            return emplace_and_grow(std::forward<Key>(key), std::forward<Args>(args)...);
        } else if (current_entry->is_empty()) [[likely]] {
            current_entry->emplace(distance_from_desired, std::forward<Key>(key), std::forward<Args>(args)...);
            ++num_elements;
            return {{current_entry}, true};
        }
        return emplace_and_push(distance_from_desired, current_entry, std::forward<Key>(key), std::forward<Args>(args)...);
    }
    // qb local modification (Huly QB-1284): the rest of emplace_new_key(), a function of its own for the insertions that
    // find an empty slot to cost no more than in 3.3.0: the entry that stands in the new one's slot is pushed on.
    template <typename Key, typename... Args>
    SKA_NOINLINE(std::pair<iterator, bool>)
    emplace_and_push(int8_t distance_from_desired, EntryPointer current_entry, Key &&key, Args &&...args) {
        using std::swap;
        value_type to_insert(std::forward<Key>(key), std::forward<Args>(args)...);
        swap(distance_from_desired, current_entry->distance_from_desired);
        swap(to_insert, current_entry->value);
        iterator result = {current_entry};
        for (++distance_from_desired, ++current_entry;; ++current_entry) {
            if (current_entry->is_empty()) {
                current_entry->emplace(distance_from_desired, std::move(to_insert));
                ++num_elements;
                return {result, true};
            } else if (current_entry->distance_from_desired < distance_from_desired) {
                swap(distance_from_desired, current_entry->distance_from_desired);
                swap(to_insert, current_entry->value);
                ++distance_from_desired;
            } else {
                ++distance_from_desired;
                if (distance_from_desired == max_lookups) [[unlikely]]
                    return grow_for_a_pushed_entry(to_insert, result.current, current_entry, given_up<Key, Args...>(key));
            }
        }
    }

    // qb local modification (Huly QB-1284): whether erase() moves a value out of its slot to die. (A function, whose body
    // is instantiated where erase() is: cl evaluates a constant of the class with the class, and a table may be a member
    // of the very type of its values, not complete yet there.)
    static constexpr bool
    leaves_its_slot_to_die() noexcept {
        return !qb::detail::dies_quietly_v<T> && std::is_nothrow_move_constructible_v<T> && std::is_nothrow_destructible_v<T>;
    }

    // The value of `current` destroyed and its slot empty, the entries that stood past their own slot one slot back. (In
    // the body of each erase, as 3.3.0 had it: a call would be an instruction or ten more.)
    SKA_EMPTYING_WALK_BODY(void)
    take_out(EntryPointer current) {
        if constexpr (std::is_nothrow_destructible_v<T>) {
            current->destroy_value();
        } else { // qb: a destructor that throws has destroyed the value all the same (Huly QB-1284)
            try {
                current->destroy_value();
            } catch (...) {
                current->distance_from_desired = -1;
                close_the_gap(current);
                throw;
            }
        }
        close_the_gap(current);
    }
    SKA_EMPTYING_WALK_BODY(void)
    close_the_gap(EntryPointer current) {
        --num_elements;
        for (EntryPointer next = current + ptrdiff_t(1); !next->is_at_desired_position(); ++current, ++next) {
            current->emplace(next->distance_from_desired - 1, std::move(next->value));
            next->destroy_value();
        }
    }

    // qb local modification (Huly QB-1284): the values of the slots [it, end) destroyed, the slots ascending -- 3.3.0's
    // order. KeepSlots marks each slot empty, for a table that keeps them; an end does not write to slots it is about to
    // free.
    template <bool KeepSlots>
    SKA_EMPTYING_WALK(void)
    destroy_values(EntryPointer it, EntryPointer end) {
        do {
            if (it->has_value()) {
                if constexpr (KeepSlots)
                    it->destroy_value();
                else
                    it->value.~T();
            }
        } while (++it != end);
    }

    // The values of the slots [first, end), a part of the table, whose destructor may run code of the program's. The
    // entries behind them take their final slots, each by a swap with the value that stands there -- marked with its rank,
    // farther than any entry stands --; then the part leaves the table; then its values die, in the table's order.
    iterator
    let_part_go(EntryPointer first, EntryPointer end) {
        using std::swap;
        constexpr int8_t   out = -2, ranked = 64;
        const int8_t       room = static_cast<int8_t>(std::min<ptrdiff_t>(end->distance_from_desired, end - first));
        const EntryPointer back = end - room;
        for (int8_t i = 0; i != room; ++i)
            back[i].distance_from_desired = static_cast<int8_t>(ranked + i);
        for (int8_t by = room; !end->is_at_desired_position(); ++end) {
            by = std::min(by, end->distance_from_desired);
            end->distance_from_desired -= by;
            swap(end->distance_from_desired, (end - by)->distance_from_desired);
            swap(end->value, (end - by)->value);
        }
        size_t count = 0;
        for (EntryPointer it = first; it != back; ++count) {
            it->distance_from_desired = out;
            while ((++it)->is_empty()) {}
        }
        for (EntryPointer it = back; it != end; ++it)
            it->distance_from_desired *= it->distance_from_desired < ranked ? 1 : -1;
        num_elements -= count + room;
        const auto die = [](EntryPointer it, int mark) {
            while (it->distance_from_desired != mark)
                ++it;
            it->distance_from_desired = -1;
            it->value.~T();
            return it + 1;
        };
        for (; count; --count)
            first = die(first, out);
        for (int rank = 0; rank != room; ++rank)
            die(back, -ranked - rank);
        return {back};
    }

    // The slots of a table, out of it.
    struct slots_taken {
        EntryPointer                                    first;
        size_t                                          slots_minus_one;
        int8_t                                          lookups;
        typename HashPolicySelector<ArgumentHash>::type policy;
        EntryPointer
        end() const {
            return first + static_cast<ptrdiff_t>(slots_minus_one + lookups);
        }
    };
    slots_taken
    take_slots() {
        const slots_taken taken = {entries, num_slots_minus_one, max_lookups, hash_policy};
        entries                 = Entry::empty_default_table();
        num_slots_minus_one     = 0;
        max_lookups             = detailv3::min_lookups - 1;
        hash_policy.reset();
        num_elements = 0;
        return taken;
    }
    void
    put_slots_back(slots_taken const &taken) {
        entries             = taken.first;
        num_slots_minus_one = taken.slots_minus_one;
        max_lookups         = taken.lookups;
        hash_policy         = taken.policy;
    }
    // rehash() in its two halves: `num_buckets` slots, empty, that are no table's yet...
    template <typename SizeIndex>
    slots_taken
    new_slots(size_t num_buckets, SizeIndex size_index) {
        slots_taken to = {nullptr, num_buckets - 1, compute_max_lookups(num_buckets), hash_policy};
        to.policy.commit(size_index);
        // (the greatest prime and its lookups are more than a size_t holds: the prime alone is refused as well)
        to.first               = AllocatorTraits::allocate(*this, std::max(num_buckets, num_buckets + to.lookups));
        const EntryPointer end = to.end();
        for (EntryPointer it = to.first; it != end; ++it)
            it->distance_from_desired = -1;
        end->distance_from_desired = Entry::special_end_value;
        return to;
    }
    // For an insertion: twice the slots, 4 at least, and as many as one value more needs under the factor. The greatest of
    // the three is taken two by two: given a list of them, Microsoft's library calls a function that reads them back from
    // the stack, two at once, just after they were written one by one (6.6 ns against 1.4, cl 19.51, Huly QB-1454).
    slots_taken
    larger_slots() {
        const size_t needed      = detailv3::slots_needed<true>(num_elements, _max_load_factor);
        size_t       num_buckets = std::max(std::max(size_t(4), 2 * bucket_count()), needed);
        const auto   size_index  = detailv3::size_with_room(hash_policy, num_buckets, num_elements + 1, _max_load_factor);
        return new_slots(num_buckets, size_index);
    }
    // ... and the table's values moved to them, its own slots freed. What stops that half-way -- an allocation refused to
    // a growth within this one, a hash that throws -- leaves the table as it was. (`first` to `last`: the slots of the
    // entries an insertion pushed on, the last of those entries in the slot of the value `inserted`.)
    void
    move_to(slots_taken const &to, value_type *inserted = nullptr, EntryPointer first = nullptr, EntryPointer last = nullptr) {
        const slots_taken old = {entries, num_slots_minus_one, max_lookups, hash_policy};
        put_slots_back(to);
        if (num_elements == 0) {
            deallocate_data(old.first, old.slots_minus_one, old.lookups);
            return;
        }
        num_elements    = 0;
        EntryPointer it = old.first;
        try {
            for (const EntryPointer end = old.end(); it != end; ++it) {
                if (it->has_value()) {
                    emplace(std::move(it->value));
                    it->distance_from_desired = -1;
                    it->value.~T();
                }
            }
        } catch (...) {
            if (first && it <= first) { // grow_for_a_pushed_entry(): the entries pushed on have not moved yet
                using std::swap; // the value's own, where it has one
                swap(*inserted, first->value);
                take_back(*inserted, first, last);
            }
            move_back(old, it);
            throw;
        }
        deallocate_data(old.first, old.slots_minus_one, old.lookups);
    }
    // The values from `it` on have not left the slots of `old`: they close up there, and the others come back. Each finds
    // a slot in reach, as before, and the factor is not asked: nothing is allocated. One whose hash throws again is let go.
    SKA_NOINLINE(void)
    move_back(slots_taken const &old, EntryPointer it) {
        const slots_taken tried  = {entries, num_slots_minus_one, max_lookups, hash_policy};
        const float       factor = std::exchange(_max_load_factor, std::numeric_limits<float>::infinity());
        put_slots_back(old);
        num_elements = 0;
        for (EntryPointer at = it; at != old.end(); ++at)
            num_elements += at->has_value();
        close_the_gap(it, it - old.first);
        for (EntryPointer at = tried.first; at != tried.end(); ++at) {
            if (at->has_value()) {
                try {
                    emplace(std::move(at->value));
                } catch (...) {
                }
                at->destroy_value();
            }
        }
        _max_load_factor = factor;
        deallocate_data(tried.first, tried.slots_minus_one, tried.lookups);
    }
    // An insertion that pushed entries on from `first` undone: each goes back to the slot it was pushed from, the first
    // one of those of the entries of its own slot, and `pushed`, the last of them, takes the value inserted.
    void
    take_back(value_type &pushed, EntryPointer first, EntryPointer last) {
        using std::swap;
        EntryPointer own = last + 1 - max_lookups; // the slot the entry in `pushed` is searched for from
        for (EntryPointer it = last;; --it) {
            const EntryPointer other = it - it->distance_from_desired;
            if (other == own)
                continue;
            swap(pushed, it->value);
            it->distance_from_desired = static_cast<int8_t>(it - own);
            if (it == first)
                return;
            own = other;
        }
    }
    std::pair<iterator, bool>
    emplace_in_larger(slots_taken const &larger, value_type &to_insert, value_type *given, EntryPointer first, EntryPointer last) {
        try {
            move_to(larger, std::addressof(to_insert), first, last);
            return emplace(std::move(to_insert));
        } catch (...) {
            using std::swap;
            if (given)
                swap(*given, to_insert);
            throw;
        }
    }
    // The same when the value is made and in its slot, `first`, and the last of the entries it pushed on, now in
    // `pushed`, finds no slot in reach after `last`.
    SKA_NOINLINE(std::pair<iterator, bool>)
    grow_for_a_pushed_entry(value_type &pushed, EntryPointer first, EntryPointer last, value_type *given) {
        using std::swap;
        slots_taken larger;
        try {
            larger = larger_slots();
        } catch (...) {
            take_back(pushed, first, last);
            if (given)
                swap(*given, pushed);
            throw;
        }
        swap(pushed, first->value);
        return emplace_in_larger(larger, pushed, given, first, last);
    }
    // Is the table still as take_slots() left it, and its allocator the one the slots came from? No storage has fewer
    // lookups than min_lookups.
    bool
    holds_no_slots(EntryAlloc const &memory) const {
        if constexpr (!AllocatorTraits::is_always_equal::value) {
            if (!(static_cast<EntryAlloc const &>(*this) == memory))
                return false;
        }
        return max_lookups == detailv3::min_lookups - 1;
    }

    // qb local modification (Huly QB-1284): a table that holds values, of a type whose destructor may run code of the
    // program's: clear()'s body, and one turn of the table's end (Ending), which gives no slots back.
    template <bool Ending>
    void
    let_values_go() {
        EntryAlloc        memory(static_cast<EntryAlloc &>(*this));
        const slots_taken taken = take_slots();
        if constexpr (Ending) {
            destroy_values<false>(taken.first, taken.end());
            deallocate_data(taken.first, taken.slots_minus_one, taken.lookups, memory);
        } else {
            if constexpr (std::is_nothrow_destructible_v<T>)
                destroy_values<true>(taken.first, taken.end());
            else
                destroy_values_that_throw(memory, taken);
            if (holds_no_slots(memory)) [[likely]]
                put_slots_back(taken);
            else
                keep_the_better_slots(memory, taken);
        }
    }

    // The slots taken come back to a table that has slots of its own by now -- a value's destructor inserted, reserved, or
    // put another table's content here. A table that holds entries keeps the slots they are in; one that holds none keeps
    // the larger of the two. No value is moved, nothing is allocated.
    SKA_NOINLINE(void)
    keep_the_better_slots(EntryAlloc &memory, slots_taken const &taken) {
        if constexpr (!AllocatorTraits::is_always_equal::value) {
            if (!(static_cast<EntryAlloc const &>(*this) == memory)) {
                deallocate_data(taken.first, taken.slots_minus_one, taken.lookups, memory);
                return;
            }
        }
        if (num_elements || taken.slots_minus_one <= num_slots_minus_one) {
            deallocate_data(taken.first, taken.slots_minus_one, taken.lookups);
            return;
        }
        deallocate_data(entries, num_slots_minus_one, max_lookups);
        put_slots_back(taken);
    }

    // The walk of clear() for values whose destructor may throw. The table that took nothing meanwhile takes the slots back
    // with the values not reached, those that stood past their own slot moved into the slots before them, all empty. A
    // table that has other content keeps it: the values not reached die here, and the exception that ended the walk goes on.
    void
    destroy_values_that_throw(EntryAlloc &memory, slots_taken const &taken) {
        EntryPointer it = taken.first;
        try {
            for (; it != taken.end(); ++it) {
                if (it->has_value())
                    it->destroy_value();
            }
        } catch (...) {
            it->distance_from_desired = -1;
            if (holds_no_slots(memory)) {
                put_slots_back(taken);
                for (EntryPointer at = it; at != taken.end(); ++at)
                    num_elements += at->has_value();
                close_the_gap(it + 1, it + 1 - entries);
            } else {
                while (++it != taken.end()) {
                    if (it->has_value()) {
                        try {
                            it->destroy_value();
                        } catch (...) { // the first exception goes on
                        }
                    }
                }
                keep_the_better_slots(memory, taken);
            }
            throw;
        }
    }

    // The `room` slots before `it` are empty: the entries from `it` on that stand past their own slot move back, each as
    // far as it may.
    SKA_EMPTYING_WALK_BODY(void)
    close_the_gap(EntryPointer it, ptrdiff_t room) {
        while (!it->is_at_desired_position()) {
            room = std::min(static_cast<ptrdiff_t>(it->distance_from_desired), room);
            (it - room)->emplace(static_cast<int8_t>(it->distance_from_desired - room), std::move(it->value));
            it->destroy_value();
            ++it;
        }
    }

    // qb local modification (Huly QB-1284): the first half of an assignment: clear() until nothing is left -- what a
    // value's destructor inserted meanwhile goes too.
    void
    empty_out() {
        if constexpr (qb::detail::dies_quietly_v<T>) {
            clear();
        } else {
            while (num_elements)
                let_values_go<false>();
        }
    }

    void
    deallocate_data(EntryPointer begin, size_t slots_minus_one, int8_t lookups) {
        deallocate_data(begin, slots_minus_one, lookups, *this);
    }
    // qb local modification (Huly QB-1284): an empty table's slots are told by their lookups -- no storage has fewer than
    // min_lookups -- and not by their address, which g++ did not follow: it warned of them freed (-Wfree-nonheap-object).
    static void
    deallocate_data(EntryPointer begin, size_t slots_minus_one, int8_t lookups, EntryAlloc &memory) {
        if (lookups >= detailv3::min_lookups) {
            AllocatorTraits::deallocate(memory, begin, slots_minus_one + lookups + 1);
        }
    }

    void
    reset_to_empty_state() {
        deallocate_data(entries, num_slots_minus_one, max_lookups);
        entries             = Entry::empty_default_table();
        num_slots_minus_one = 0;
        hash_policy.reset();
        max_lookups = detailv3::min_lookups - 1;
    }

    template <typename U>
    size_t
    hash_object(const U &key) {
        return static_cast<Hasher &>(*this)(key);
    }
    template <typename U>
    size_t
    hash_object(const U &key) const {
        return static_cast<const Hasher &>(*this)(key);
    }
    template <typename L, typename R>
    bool
    compares_equal(const L &lhs, const R &rhs) {
        return static_cast<Equal &>(*this)(lhs, rhs);
    }

    struct convertible_to_iterator {
        EntryPointer it;

        operator iterator() {
            if (it->has_value())
                return {it};
            else
                return ++iterator{it};
        }
        operator const_iterator() {
            if (it->has_value())
                return {it};
            else
                return ++const_iterator{it};
        }
    };
};
} // namespace detailv3

struct prime_number_hash_policy {
    static size_t
    mod0(size_t) {
        return 0u;
    }
    static size_t
    mod2(size_t hash) {
        return hash % 2u;
    }
    static size_t
    mod3(size_t hash) {
        return hash % 3u;
    }
    static size_t
    mod5(size_t hash) {
        return hash % 5u;
    }
    static size_t
    mod7(size_t hash) {
        return hash % 7u;
    }
    static size_t
    mod11(size_t hash) {
        return hash % 11u;
    }
    static size_t
    mod13(size_t hash) {
        return hash % 13u;
    }
    static size_t
    mod17(size_t hash) {
        return hash % 17u;
    }
    static size_t
    mod23(size_t hash) {
        return hash % 23u;
    }
    static size_t
    mod29(size_t hash) {
        return hash % 29u;
    }
    static size_t
    mod37(size_t hash) {
        return hash % 37u;
    }
    static size_t
    mod47(size_t hash) {
        return hash % 47u;
    }
    static size_t
    mod59(size_t hash) {
        return hash % 59u;
    }
    static size_t
    mod73(size_t hash) {
        return hash % 73u;
    }
    static size_t
    mod97(size_t hash) {
        return hash % 97u;
    }
    static size_t
    mod127(size_t hash) {
        return hash % 127u;
    }
    static size_t
    mod151(size_t hash) {
        return hash % 151u;
    }
    static size_t
    mod197(size_t hash) {
        return hash % 197u;
    }
    static size_t
    mod251(size_t hash) {
        return hash % 251u;
    }
    static size_t
    mod313(size_t hash) {
        return hash % 313u;
    }
    static size_t
    mod397(size_t hash) {
        return hash % 397u;
    }
    static size_t
    mod499(size_t hash) {
        return hash % 499u;
    }
    static size_t
    mod631(size_t hash) {
        return hash % 631u;
    }
    static size_t
    mod797(size_t hash) {
        return hash % 797u;
    }
    static size_t
    mod1009(size_t hash) {
        return hash % 1009u;
    }
    static size_t
    mod1259(size_t hash) {
        return hash % 1259u;
    }
    static size_t
    mod1597(size_t hash) {
        return hash % 1597u;
    }
    static size_t
    mod2011(size_t hash) {
        return hash % 2011u;
    }
    static size_t
    mod2539(size_t hash) {
        return hash % 2539u;
    }
    static size_t
    mod3203(size_t hash) {
        return hash % 3203u;
    }
    static size_t
    mod4027(size_t hash) {
        return hash % 4027u;
    }
    static size_t
    mod5087(size_t hash) {
        return hash % 5087u;
    }
    static size_t
    mod6421(size_t hash) {
        return hash % 6421u;
    }
    static size_t
    mod8089(size_t hash) {
        return hash % 8089u;
    }
    static size_t
    mod10193(size_t hash) {
        return hash % 10193u;
    }
    static size_t
    mod12853(size_t hash) {
        return hash % 12853u;
    }
    static size_t
    mod16193(size_t hash) {
        return hash % 16193u;
    }
    static size_t
    mod20399(size_t hash) {
        return hash % 20399u;
    }
    static size_t
    mod25717(size_t hash) {
        return hash % 25717u;
    }
    static size_t
    mod32401(size_t hash) {
        return hash % 32401u;
    }
    static size_t
    mod40823(size_t hash) {
        return hash % 40823u;
    }
    static size_t
    mod51437(size_t hash) {
        return hash % 51437u;
    }
    static size_t
    mod64811(size_t hash) {
        return hash % 64811u;
    }
    static size_t
    mod81649(size_t hash) {
        return hash % 81649u;
    }
    static size_t
    mod102877(size_t hash) {
        return hash % 102877u;
    }
    static size_t
    mod129607(size_t hash) {
        return hash % 129607u;
    }
    static size_t
    mod163307(size_t hash) {
        return hash % 163307u;
    }
    static size_t
    mod205759(size_t hash) {
        return hash % 205759u;
    }
    static size_t
    mod259229(size_t hash) {
        return hash % 259229u;
    }
    static size_t
    mod326617(size_t hash) {
        return hash % 326617u;
    }
    static size_t
    mod411527(size_t hash) {
        return hash % 411527u;
    }
    static size_t
    mod518509(size_t hash) {
        return hash % 518509u;
    }
    static size_t
    mod653267(size_t hash) {
        return hash % 653267u;
    }
    static size_t
    mod823117(size_t hash) {
        return hash % 823117u;
    }
    static size_t
    mod1037059(size_t hash) {
        return hash % 1037059u;
    }
    static size_t
    mod1306601(size_t hash) {
        return hash % 1306601u;
    }
    static size_t
    mod1646237(size_t hash) {
        return hash % 1646237u;
    }
    static size_t
    mod2074129(size_t hash) {
        return hash % 2074129u;
    }
    static size_t
    mod2613229(size_t hash) {
        return hash % 2613229u;
    }
    static size_t
    mod3292489(size_t hash) {
        return hash % 3292489u;
    }
    static size_t
    mod4148279(size_t hash) {
        return hash % 4148279u;
    }
    static size_t
    mod5226491(size_t hash) {
        return hash % 5226491u;
    }
    static size_t
    mod6584983(size_t hash) {
        return hash % 6584983u;
    }
    static size_t
    mod8296553(size_t hash) {
        return hash % 8296553u;
    }
    static size_t
    mod10453007(size_t hash) {
        return hash % 10453007u;
    }
    static size_t
    mod13169977(size_t hash) {
        return hash % 13169977u;
    }
    static size_t
    mod16593127(size_t hash) {
        return hash % 16593127u;
    }
    static size_t
    mod20906033(size_t hash) {
        return hash % 20906033u;
    }
    static size_t
    mod26339969(size_t hash) {
        return hash % 26339969u;
    }
    static size_t
    mod33186281(size_t hash) {
        return hash % 33186281u;
    }
    static size_t
    mod41812097(size_t hash) {
        return hash % 41812097u;
    }
    static size_t
    mod52679969(size_t hash) {
        return hash % 52679969u;
    }
    static size_t
    mod66372617(size_t hash) {
        return hash % 66372617u;
    }
    static size_t
    mod83624237(size_t hash) {
        return hash % 83624237u;
    }
    static size_t
    mod105359939(size_t hash) {
        return hash % 105359939u;
    }
    static size_t
    mod132745199(size_t hash) {
        return hash % 132745199u;
    }
    static size_t
    mod167248483(size_t hash) {
        return hash % 167248483u;
    }
    static size_t
    mod210719881(size_t hash) {
        return hash % 210719881u;
    }
    static size_t
    mod265490441(size_t hash) {
        return hash % 265490441u;
    }
    static size_t
    mod334496971(size_t hash) {
        return hash % 334496971u;
    }
    static size_t
    mod421439783(size_t hash) {
        return hash % 421439783u;
    }
    static size_t
    mod530980861(size_t hash) {
        return hash % 530980861u;
    }
    static size_t
    mod668993977(size_t hash) {
        return hash % 668993977u;
    }
    static size_t
    mod842879579(size_t hash) {
        return hash % 842879579u;
    }
    static size_t
    mod1061961721(size_t hash) {
        return hash % 1061961721u;
    }
    static size_t
    mod1337987929(size_t hash) {
        return hash % 1337987929u;
    }
    static size_t
    mod1685759167(size_t hash) {
        return hash % 1685759167u;
    }
    static size_t
    mod2123923447(size_t hash) {
        return hash % 2123923447u;
    }
    static size_t
    mod2675975881(size_t hash) {
        return hash % 2675975881u;
    }
    static size_t
    mod3371518343(size_t hash) {
        return hash % 3371518343u;
    }
    static size_t
    mod4247846927(size_t hash) {
        return hash % 4247846927u;
    }

#ifdef ENV64BIT
    static size_t
    mod5351951779(size_t hash) {
        return hash % 5351951779llu;
    }
    static size_t
    mod6743036717(size_t hash) {
        return hash % 6743036717llu;
    }
    static size_t
    mod8495693897(size_t hash) {
        return hash % 8495693897llu;
    }
    static size_t
    mod10703903591(size_t hash) {
        return hash % 10703903591llu;
    }
    static size_t
    mod13486073473(size_t hash) {
        return hash % 13486073473llu;
    }
    static size_t
    mod16991387857(size_t hash) {
        return hash % 16991387857llu;
    }
    static size_t
    mod21407807219(size_t hash) {
        return hash % 21407807219llu;
    }
    static size_t
    mod26972146961(size_t hash) {
        return hash % 26972146961llu;
    }
    static size_t
    mod33982775741(size_t hash) {
        return hash % 33982775741llu;
    }
    static size_t
    mod42815614441(size_t hash) {
        return hash % 42815614441llu;
    }
    static size_t
    mod53944293929(size_t hash) {
        return hash % 53944293929llu;
    }
    static size_t
    mod67965551447(size_t hash) {
        return hash % 67965551447llu;
    }
    static size_t
    mod85631228929(size_t hash) {
        return hash % 85631228929llu;
    }
    static size_t
    mod107888587883(size_t hash) {
        return hash % 107888587883llu;
    }
    static size_t
    mod135931102921(size_t hash) {
        return hash % 135931102921llu;
    }
    static size_t
    mod171262457903(size_t hash) {
        return hash % 171262457903llu;
    }
    static size_t
    mod215777175787(size_t hash) {
        return hash % 215777175787llu;
    }
    static size_t
    mod271862205833(size_t hash) {
        return hash % 271862205833llu;
    }
    static size_t
    mod342524915839(size_t hash) {
        return hash % 342524915839llu;
    }
    static size_t
    mod431554351609(size_t hash) {
        return hash % 431554351609llu;
    }
    static size_t
    mod543724411781(size_t hash) {
        return hash % 543724411781llu;
    }
    static size_t
    mod685049831731(size_t hash) {
        return hash % 685049831731llu;
    }
    static size_t
    mod863108703229(size_t hash) {
        return hash % 863108703229llu;
    }
    static size_t
    mod1087448823553(size_t hash) {
        return hash % 1087448823553llu;
    }
    static size_t
    mod1370099663459(size_t hash) {
        return hash % 1370099663459llu;
    }
    static size_t
    mod1726217406467(size_t hash) {
        return hash % 1726217406467llu;
    }
    static size_t
    mod2174897647073(size_t hash) {
        return hash % 2174897647073llu;
    }
    static size_t
    mod2740199326961(size_t hash) {
        return hash % 2740199326961llu;
    }
    static size_t
    mod3452434812973(size_t hash) {
        return hash % 3452434812973llu;
    }
    static size_t
    mod4349795294267(size_t hash) {
        return hash % 4349795294267llu;
    }
    static size_t
    mod5480398654009(size_t hash) {
        return hash % 5480398654009llu;
    }
    static size_t
    mod6904869625999(size_t hash) {
        return hash % 6904869625999llu;
    }
    static size_t
    mod8699590588571(size_t hash) {
        return hash % 8699590588571llu;
    }
    static size_t
    mod10960797308051(size_t hash) {
        return hash % 10960797308051llu;
    }
    static size_t
    mod13809739252051(size_t hash) {
        return hash % 13809739252051llu;
    }
    static size_t
    mod17399181177241(size_t hash) {
        return hash % 17399181177241llu;
    }
    static size_t
    mod21921594616111(size_t hash) {
        return hash % 21921594616111llu;
    }
    static size_t
    mod27619478504183(size_t hash) {
        return hash % 27619478504183llu;
    }
    static size_t
    mod34798362354533(size_t hash) {
        return hash % 34798362354533llu;
    }
    static size_t
    mod43843189232363(size_t hash) {
        return hash % 43843189232363llu;
    }
    static size_t
    mod55238957008387(size_t hash) {
        return hash % 55238957008387llu;
    }
    static size_t
    mod69596724709081(size_t hash) {
        return hash % 69596724709081llu;
    }
    static size_t
    mod87686378464759(size_t hash) {
        return hash % 87686378464759llu;
    }
    static size_t
    mod110477914016779(size_t hash) {
        return hash % 110477914016779llu;
    }
    static size_t
    mod139193449418173(size_t hash) {
        return hash % 139193449418173llu;
    }
    static size_t
    mod175372756929481(size_t hash) {
        return hash % 175372756929481llu;
    }
    static size_t
    mod220955828033581(size_t hash) {
        return hash % 220955828033581llu;
    }
    static size_t
    mod278386898836457(size_t hash) {
        return hash % 278386898836457llu;
    }
    static size_t
    mod350745513859007(size_t hash) {
        return hash % 350745513859007llu;
    }
    static size_t
    mod441911656067171(size_t hash) {
        return hash % 441911656067171llu;
    }
    static size_t
    mod556773797672909(size_t hash) {
        return hash % 556773797672909llu;
    }
    static size_t
    mod701491027718027(size_t hash) {
        return hash % 701491027718027llu;
    }
    static size_t
    mod883823312134381(size_t hash) {
        return hash % 883823312134381llu;
    }
    static size_t
    mod1113547595345903(size_t hash) {
        return hash % 1113547595345903llu;
    }
    static size_t
    mod1402982055436147(size_t hash) {
        return hash % 1402982055436147llu;
    }
    static size_t
    mod1767646624268779(size_t hash) {
        return hash % 1767646624268779llu;
    }
    static size_t
    mod2227095190691797(size_t hash) {
        return hash % 2227095190691797llu;
    }
    static size_t
    mod2805964110872297(size_t hash) {
        return hash % 2805964110872297llu;
    }
    static size_t
    mod3535293248537579(size_t hash) {
        return hash % 3535293248537579llu;
    }
    static size_t
    mod4454190381383713(size_t hash) {
        return hash % 4454190381383713llu;
    }
    static size_t
    mod5611928221744609(size_t hash) {
        return hash % 5611928221744609llu;
    }
    static size_t
    mod7070586497075177(size_t hash) {
        return hash % 7070586497075177llu;
    }
    static size_t
    mod8908380762767489(size_t hash) {
        return hash % 8908380762767489llu;
    }
    static size_t
    mod11223856443489329(size_t hash) {
        return hash % 11223856443489329llu;
    }
    static size_t
    mod14141172994150357(size_t hash) {
        return hash % 14141172994150357llu;
    }
    static size_t
    mod17816761525534927(size_t hash) {
        return hash % 17816761525534927llu;
    }
    static size_t
    mod22447712886978529(size_t hash) {
        return hash % 22447712886978529llu;
    }
    static size_t
    mod28282345988300791(size_t hash) {
        return hash % 28282345988300791llu;
    }
    static size_t
    mod35633523051069991(size_t hash) {
        return hash % 35633523051069991llu;
    }
    static size_t
    mod44895425773957261(size_t hash) {
        return hash % 44895425773957261llu;
    }
    static size_t
    mod56564691976601587(size_t hash) {
        return hash % 56564691976601587llu;
    }
    static size_t
    mod71267046102139967(size_t hash) {
        return hash % 71267046102139967llu;
    }
    static size_t
    mod89790851547914507(size_t hash) {
        return hash % 89790851547914507llu;
    }
    static size_t
    mod113129383953203213(size_t hash) {
        return hash % 113129383953203213llu;
    }
    static size_t
    mod142534092204280003(size_t hash) {
        return hash % 142534092204280003llu;
    }
    static size_t
    mod179581703095829107(size_t hash) {
        return hash % 179581703095829107llu;
    }
    static size_t
    mod226258767906406483(size_t hash) {
        return hash % 226258767906406483llu;
    }
    static size_t
    mod285068184408560057(size_t hash) {
        return hash % 285068184408560057llu;
    }
    static size_t
    mod359163406191658253(size_t hash) {
        return hash % 359163406191658253llu;
    }
    static size_t
    mod452517535812813007(size_t hash) {
        return hash % 452517535812813007llu;
    }
    static size_t
    mod570136368817120201(size_t hash) {
        return hash % 570136368817120201llu;
    }
    static size_t
    mod718326812383316683(size_t hash) {
        return hash % 718326812383316683llu;
    }
    static size_t
    mod905035071625626043(size_t hash) {
        return hash % 905035071625626043llu;
    }
    static size_t
    mod1140272737634240411(size_t hash) {
        return hash % 1140272737634240411llu;
    }
    static size_t
    mod1436653624766633509(size_t hash) {
        return hash % 1436653624766633509llu;
    }
    static size_t
    mod1810070143251252131(size_t hash) {
        return hash % 1810070143251252131llu;
    }
    static size_t
    mod2280545475268481167(size_t hash) {
        return hash % 2280545475268481167llu;
    }
    static size_t
    mod2873307249533267101(size_t hash) {
        return hash % 2873307249533267101llu;
    }
    static size_t
    mod3620140286502504283(size_t hash) {
        return hash % 3620140286502504283llu;
    }
    static size_t
    mod4561090950536962147(size_t hash) {
        return hash % 4561090950536962147llu;
    }
    static size_t
    mod5746614499066534157(size_t hash) {
        return hash % 5746614499066534157llu;
    }
    static size_t
    mod7240280573005008577(size_t hash) {
        return hash % 7240280573005008577llu;
    }
    static size_t
    mod9122181901073924329(size_t hash) {
        return hash % 9122181901073924329llu;
    }
    static size_t
    mod11493228998133068689(size_t hash) {
        return hash % 11493228998133068689llu;
    }
    static size_t
    mod14480561146010017169(size_t hash) {
        return hash % 14480561146010017169llu;
    }
    static size_t
    mod18446744073709551557(size_t hash) {
        return hash % 18446744073709551557llu;
    }
#endif

    using mod_function = size_t (*)(size_t);

    mod_function
    next_size_over(size_t &size) const {
        // prime numbers generated by the following method:
        // 1. start with a prime p = 2
        // 2. go to wolfram alpha and get p = NextPrime(2 * p)
        // 3. repeat 2. until you overflow 64 bits
        // you now have large gaps which you would hit if somebody called reserve() with
        // an unlucky number.
        // 4. to fill the gaps for every prime p go to wolfram alpha and get
        // ClosestPrime(p * 2^(1/3)) and ClosestPrime(p * 2^(2/3)) and put those in the
        // gaps
        // 5. get PrevPrime(2^64) and put it at the end
        static constexpr const size_t prime_list[] = {
            2u,
            3u,
            5u,
            7u,
            11u,
            13u,
            17u,
            23u,
            29u,
            37u,
            47u,
            59u,
            73u,
            97u,
            127u,
            151u,
            197u,
            251u,
            313u,
            397u,
            499u,
            631u,
            797u,
            1009u,
            1259u,
            1597u,
            2011u,
            2539u,
            3203u,
            4027u,
            5087u,
            6421u,
            8089u,
            10193u,
            12853u,
            16193u,
            20399u,
            25717u,
            32401u,
            40823u,
            51437u,
            64811u,
            81649u,
            102877u,
            129607u,
            163307u,
            205759u,
            259229u,
            326617u,
            411527u,
            518509u,
            653267u,
            823117u,
            1037059u,
            1306601u,
            1646237u,
            2074129u,
            2613229u,
            3292489u,
            4148279u,
            5226491u,
            6584983u,
            8296553u,
            10453007u,
            13169977u,
            16593127u,
            20906033u,
            26339969u,
            33186281u,
            41812097u,
            52679969u,
            66372617u,
            83624237u,
            105359939u,
            132745199u,
            167248483u,
            210719881u,
            265490441u,
            334496971u,
            421439783u,
            530980861u,
            668993977u,
            842879579u,
            1061961721u,
            1337987929u,
            1685759167u,
            2123923447u,
            2675975881u,
            3371518343u,
            4247846927u
#ifdef ENV64BIT
            ,
            5351951779llu,
            6743036717llu,
            8495693897llu,
            10703903591llu,
            13486073473llu,
            16991387857llu,
            21407807219llu,
            26972146961llu,
            33982775741llu,
            42815614441llu,
            53944293929llu,
            67965551447llu,
            85631228929llu,
            107888587883llu,
            135931102921llu,
            171262457903llu,
            215777175787llu,
            271862205833llu,
            342524915839llu,
            431554351609llu,
            543724411781llu,
            685049831731llu,
            863108703229llu,
            1087448823553llu,
            1370099663459llu,
            1726217406467llu,
            2174897647073llu,
            2740199326961llu,
            3452434812973llu,
            4349795294267llu,
            5480398654009llu,
            6904869625999llu,
            8699590588571llu,
            10960797308051llu,
            13809739252051llu,
            17399181177241llu,
            21921594616111llu,
            27619478504183llu,
            34798362354533llu,
            43843189232363llu,
            55238957008387llu,
            69596724709081llu,
            87686378464759llu,
            110477914016779llu,
            139193449418173llu,
            175372756929481llu,
            220955828033581llu,
            278386898836457llu,
            350745513859007llu,
            441911656067171llu,
            556773797672909llu,
            701491027718027llu,
            883823312134381llu,
            1113547595345903llu,
            1402982055436147llu,
            1767646624268779llu,
            2227095190691797llu,
            2805964110872297llu,
            3535293248537579llu,
            4454190381383713llu,
            5611928221744609llu,
            7070586497075177llu,
            8908380762767489llu,
            11223856443489329llu,
            14141172994150357llu,
            17816761525534927llu,
            22447712886978529llu,
            28282345988300791llu,
            35633523051069991llu,
            44895425773957261llu,
            56564691976601587llu,
            71267046102139967llu,
            89790851547914507llu,
            113129383953203213llu,
            142534092204280003llu,
            179581703095829107llu,
            226258767906406483llu,
            285068184408560057llu,
            359163406191658253llu,
            452517535812813007llu,
            570136368817120201llu,
            718326812383316683llu,
            905035071625626043llu,
            1140272737634240411llu,
            1436653624766633509llu,
            1810070143251252131llu,
            2280545475268481167llu,
            2873307249533267101llu,
            3620140286502504283llu,
            4561090950536962147llu,
            5746614499066534157llu,
            7240280573005008577llu,
            9122181901073924329llu,
            11493228998133068689llu,
            14480561146010017169llu,
            18446744073709551557llu
#endif
        };
        static constexpr size_t (*const mod_functions[])(size_t) = {
            &mod0,
            &mod2,
            &mod3,
            &mod5,
            &mod7,
            &mod11,
            &mod13,
            &mod17,
            &mod23,
            &mod29,
            &mod37,
            &mod47,
            &mod59,
            &mod73,
            &mod97,
            &mod127,
            &mod151,
            &mod197,
            &mod251,
            &mod313,
            &mod397,
            &mod499,
            &mod631,
            &mod797,
            &mod1009,
            &mod1259,
            &mod1597,
            &mod2011,
            &mod2539,
            &mod3203,
            &mod4027,
            &mod5087,
            &mod6421,
            &mod8089,
            &mod10193,
            &mod12853,
            &mod16193,
            &mod20399,
            &mod25717,
            &mod32401,
            &mod40823,
            &mod51437,
            &mod64811,
            &mod81649,
            &mod102877,
            &mod129607,
            &mod163307,
            &mod205759,
            &mod259229,
            &mod326617,
            &mod411527,
            &mod518509,
            &mod653267,
            &mod823117,
            &mod1037059,
            &mod1306601,
            &mod1646237,
            &mod2074129,
            &mod2613229,
            &mod3292489,
            &mod4148279,
            &mod5226491,
            &mod6584983,
            &mod8296553,
            &mod10453007,
            &mod13169977,
            &mod16593127,
            &mod20906033,
            &mod26339969,
            &mod33186281,
            &mod41812097,
            &mod52679969,
            &mod66372617,
            &mod83624237,
            &mod105359939,
            &mod132745199,
            &mod167248483,
            &mod210719881,
            &mod265490441,
            &mod334496971,
            &mod421439783,
            &mod530980861,
            &mod668993977,
            &mod842879579,
            &mod1061961721,
            &mod1337987929,
            &mod1685759167,
            &mod2123923447,
            &mod2675975881,
            &mod3371518343,
            &mod4247846927

#ifdef ENV64BIT
            ,
            &mod5351951779,
            &mod6743036717,
            &mod8495693897,
            &mod10703903591,
            &mod13486073473,
            &mod16991387857,
            &mod21407807219,
            &mod26972146961,
            &mod33982775741,
            &mod42815614441,
            &mod53944293929,
            &mod67965551447,
            &mod85631228929,
            &mod107888587883,
            &mod135931102921,
            &mod171262457903,
            &mod215777175787,
            &mod271862205833,
            &mod342524915839,
            &mod431554351609,
            &mod543724411781,
            &mod685049831731,
            &mod863108703229,
            &mod1087448823553,
            &mod1370099663459,
            &mod1726217406467,
            &mod2174897647073,
            &mod2740199326961,
            &mod3452434812973,
            &mod4349795294267,
            &mod5480398654009,
            &mod6904869625999,
            &mod8699590588571,
            &mod10960797308051,
            &mod13809739252051,
            &mod17399181177241,
            &mod21921594616111,
            &mod27619478504183,
            &mod34798362354533,
            &mod43843189232363,
            &mod55238957008387,
            &mod69596724709081,
            &mod87686378464759,
            &mod110477914016779,
            &mod139193449418173,
            &mod175372756929481,
            &mod220955828033581,
            &mod278386898836457,
            &mod350745513859007,
            &mod441911656067171,
            &mod556773797672909,
            &mod701491027718027,
            &mod883823312134381,
            &mod1113547595345903,
            &mod1402982055436147,
            &mod1767646624268779,
            &mod2227095190691797,
            &mod2805964110872297,
            &mod3535293248537579,
            &mod4454190381383713,
            &mod5611928221744609,
            &mod7070586497075177,
            &mod8908380762767489,
            &mod11223856443489329,
            &mod14141172994150357,
            &mod17816761525534927,
            &mod22447712886978529,
            &mod28282345988300791,
            &mod35633523051069991,
            &mod44895425773957261,
            &mod56564691976601587,
            &mod71267046102139967,
            &mod89790851547914507,
            &mod113129383953203213,
            &mod142534092204280003,
            &mod179581703095829107,
            &mod226258767906406483,
            &mod285068184408560057,
            &mod359163406191658253,
            &mod452517535812813007,
            &mod570136368817120201,
            &mod718326812383316683,
            &mod905035071625626043,
            &mod1140272737634240411,
            &mod1436653624766633509,
            &mod1810070143251252131,
            &mod2280545475268481167,
            &mod2873307249533267101,
            &mod3620140286502504283,
            &mod4561090950536962147,
            &mod5746614499066534157,
            &mod7240280573005008577,
            &mod9122181901073924329,
            &mod11493228998133068689,
            &mod14480561146010017169,
            &mod18446744073709551557
#endif
        };
        const size_t *found = std::lower_bound(std::begin(prime_list), std::end(prime_list) - 1, size);
        size                = *found;
        return mod_functions[1 + found - prime_list];
    }
    void
    commit(mod_function new_mod_function) {
        current_mod_function = new_mod_function;
    }
    void
    reset() {
        current_mod_function = &mod0;
    }

    size_t
    index_for_hash(size_t hash, size_t /*num_slots_minus_one*/) const {
        return current_mod_function(hash);
    }
    size_t
    keep_in_range(size_t index, size_t num_slots_minus_one) const {
        return index > num_slots_minus_one ? current_mod_function(index) : index;
    }

private:
    mod_function current_mod_function = &mod0;
};

struct power_of_two_hash_policy {
    size_t
    index_for_hash(size_t hash, size_t num_slots_minus_one) const {
        return hash & num_slots_minus_one;
    }
    size_t
    keep_in_range(size_t index, size_t num_slots_minus_one) const {
        return index_for_hash(index, num_slots_minus_one);
    }
    int8_t
    next_size_over(size_t &size) const {
        // qb local modification (Huly QB-1284): past 2^63 the size asked for is refused, by the allocation of 2^63 slots.
        // Upstream made an array of none, which the next search read past its end.
        size = detailv3::next_power_of_two(std::min(size, detailv3::greatest_power_of_two));
        return 0;
    }
    void
    commit(int8_t) {}
    void
    reset() {}
};

struct fibonacci_hash_policy {
    size_t
    index_for_hash(size_t hash, size_t /*num_slots_minus_one*/) const {
        return (11400714819323198485ull * hash) >> shift;
    }
    size_t
    keep_in_range(size_t index, size_t num_slots_minus_one) const {
        return index & num_slots_minus_one;
    }

    int8_t
    next_size_over(size_t &size) const {
        // qb local modification (Huly QB-1284): the power of two and its log2 from one count of leading zeros, where
        // upstream smeared the bits down and looked the log2 up. Two slots at least, and past 2^63, as upstream's.
        const int bits = size > detailv3::greatest_power_of_two ? 1 : static_cast<int>(std::bit_width(std::max(size, size_t(2)) - 1));
        size           = size_t(1) << bits;
        return static_cast<int8_t>(64 - bits);
    }
    void
    commit(int8_t val) {
        this->shift = val;
    }
    void
    reset() {
        shift = 63;
    }

private:
    int8_t shift = 63;
};

template <typename K, typename V, typename H = std::hash<K>, typename E = std::equal_to<K>, typename A = std::allocator<std::pair<K, V>>>
class flat_hash_map
    : public detailv3::sherwood_v3_table<
          std::pair<K, V>, K, H, detailv3::KeyOrValueHasher<K, std::pair<K, V>, H>, E, detailv3::KeyOrValueEquality<K, std::pair<K, V>, E>, A,
          typename std::allocator_traits<A>::template rebind_alloc<detailv3::sherwood_v3_entry<std::pair<K, V>>>> {
    using Table =
        detailv3::sherwood_v3_table<std::pair<K, V>, K, H, detailv3::KeyOrValueHasher<K, std::pair<K, V>, H>, E,
                                    detailv3::KeyOrValueEquality<K, std::pair<K, V>, E>, A,
                                    typename std::allocator_traits<A>::template rebind_alloc<detailv3::sherwood_v3_entry<std::pair<K, V>>>>;

public:
    using key_type    = K;
    using mapped_type = V;

    using Table::Table;
    flat_hash_map() {}

    inline V &
    operator[](const K &key) {
        return emplace(key, convertible_to_value()).first->second;
    }
    inline V &
    operator[](K &&key) {
        return emplace(std::move(key), convertible_to_value()).first->second;
    }
    V &
    at(const K &key) {
        auto found = this->find(key);
        if (found == this->end())
            throw std::out_of_range("Argument passed to at() was not in the map.");
        return found->second;
    }
    const V &
    at(const K &key) const {
        auto found = this->find(key);
        if (found == this->end())
            throw std::out_of_range("Argument passed to at() was not in the map.");
        return found->second;
    }

    using Table::emplace;
    std::pair<typename Table::iterator, bool>
    emplace() {
        return emplace(key_type(), convertible_to_value());
    }
    template <typename M>
    std::pair<typename Table::iterator, bool>
    insert_or_assign(const key_type &key, M &&m) {
        auto emplace_result = emplace(key, std::forward<M>(m));
        if (!emplace_result.second)
            emplace_result.first->second = std::forward<M>(m);
        return emplace_result;
    }
    template <typename M>
    std::pair<typename Table::iterator, bool>
    insert_or_assign(key_type &&key, M &&m) {
        auto emplace_result = emplace(std::move(key), std::forward<M>(m));
        if (!emplace_result.second)
            emplace_result.first->second = std::forward<M>(m);
        return emplace_result;
    }
    template <typename M>
    typename Table::iterator
    insert_or_assign(typename Table::const_iterator, const key_type &key, M &&m) {
        return insert_or_assign(key, std::forward<M>(m)).first;
    }
    template <typename M>
    typename Table::iterator
    insert_or_assign(typename Table::const_iterator, key_type &&key, M &&m) {
        return insert_or_assign(std::move(key), std::forward<M>(m)).first;
    }

    template <typename... Args>
    std::pair<typename Table::iterator, bool>
    try_emplace(const key_type &key, Args &&...args) {
        return this->try_emplace_impl(key, std::forward<Args>(args)...);
    }

    template <typename... Args>
    std::pair<typename Table::iterator, bool>
    try_emplace(key_type &&key, Args &&...args) {
        return try_emplace_impl(std::forward<key_type>(key), std::forward<Args>(args)...);
    }

    template <typename... Args>
    typename Table::iterator
    try_emplace(typename Table::const_iterator, const key_type &key, Args &&...args) {
        return try_emplace(key, std::forward<Args>(args)...).first;
    }
    template <typename... Args>
    typename Table::iterator
    try_emplace(typename Table::const_iterator, key_type &&key, Args &&...args) {
        return try_emplace(std::forward<key_type>(key), std::forward<Args>(args)...).first;
    }

    // qb local modification (Huly QB-1004): std::unordered_map::merge for the open-addressing map, which had none. An
    // element whose key is absent here MOVES in and leaves `source`; one whose key is already here stays in `source`,
    // untouched -- the node map's contract (unordered_map.hpp), minus the node: a flat table relocates its elements
    // (growth, robin-hood displacement), so a pointer to a merged element does not survive, as no flat-table insertion
    // keeps one. One lookup per element: emplace() only reads its arguments on a hit, and moves them only on a miss.
    template <typename K2, typename V2, typename H2, typename E2, typename A2>
    void
    merge(flat_hash_map<K2, V2, H2, E2, A2> &source) {
        if (static_cast<const void *>(&source) == static_cast<const void *>(this))
            return; // every key of a map is already in it
        for (auto it = source.begin(); it != source.end();) {
            if (this->emplace(std::move(it->first), std::move(it->second)).second)
                it = source.erase(it);
            else
                ++it;
        }
    }

    template <typename K2, typename V2, typename H2, typename E2, typename A2>
    void
    merge(flat_hash_map<K2, V2, H2, E2, A2> &&source) {
        merge(source);
    }

    friend bool
    operator==(const flat_hash_map &lhs, const flat_hash_map &rhs) {
        if (lhs.size() != rhs.size())
            return false;
        for (const typename Table::value_type &value : lhs) {
            auto found = rhs.find(value.first);
            if (found == rhs.end())
                return false;
            else if (value.second != found->second)
                return false;
        }
        return true;
    }
    friend bool
    operator!=(const flat_hash_map &lhs, const flat_hash_map &rhs) {
        return !(lhs == rhs);
    }

private:
    struct convertible_to_value {
        operator V() const {
            return V();
        }
    };

    // qb local modification (Huly QB-369): on a miss the mapped value is built from ALL of `args` --
    // zero, one or several -- as std::unordered_map::try_emplace does; upstream forwarded `key, args...`
    // to the PAIR's constructor, so `try_emplace(k)` and `try_emplace(k, a, b)` did not compile. The
    // pair is built piecewise, then moved into its slot: this open-addressing table relocates its
    // elements anyway (growth, robin-hood displacement), so it requires them movable. On a hit nothing
    // is constructed.
    template <typename KeyType = key_type, class... Args>
    std::pair<typename Table::iterator, bool>
    try_emplace_impl(KeyType &&key, Args &&...args) {
        auto res = this->find(key);
        if (res == this->end())
            return this->emplace(std::pair<K, V>(std::piecewise_construct, std::forward_as_tuple(std::forward<KeyType>(key)),
                                                 std::forward_as_tuple(std::forward<Args>(args)...)));
        return {{res}, false};
    }
};

template <typename T, typename H = std::hash<T>, typename E = std::equal_to<T>, typename A = std::allocator<T>>
class flat_hash_set
    : public detailv3::sherwood_v3_table<T, T, H, detailv3::functor_storage<size_t, H>, E, detailv3::functor_storage<bool, E>, A,
                                         typename std::allocator_traits<A>::template rebind_alloc<detailv3::sherwood_v3_entry<T>>> {
    using Table = detailv3::sherwood_v3_table<T, T, H, detailv3::functor_storage<size_t, H>, E, detailv3::functor_storage<bool, E>, A,
                                              typename std::allocator_traits<A>::template rebind_alloc<detailv3::sherwood_v3_entry<T>>>;

public:
    using key_type = T;

    using Table::Table;
    flat_hash_set() {}

    template <typename... Args>
    std::pair<typename Table::iterator, bool>
    emplace(Args &&...args) {
        return Table::emplace(T(std::forward<Args>(args)...));
    }
    std::pair<typename Table::iterator, bool>
    emplace(const key_type &arg) {
        return Table::emplace(arg);
    }
    std::pair<typename Table::iterator, bool>
    emplace(key_type &arg) {
        return Table::emplace(arg);
    }
    std::pair<typename Table::iterator, bool>
    emplace(const key_type &&arg) {
        return Table::emplace(std::move(arg));
    }
    std::pair<typename Table::iterator, bool>
    emplace(key_type &&arg) {
        return Table::emplace(std::move(arg));
    }

    // qb local modification (Huly QB-1004): std::unordered_set::merge for the open-addressing set, which had none --
    // the keys absent here move in and leave `source`, the others stay (see flat_hash_map::merge). The source holds the
    // same element type, as std's does: emplace() of another type builds a T before its lookup, emptying a kept one.
    template <typename H2, typename E2, typename A2>
    void
    merge(flat_hash_set<T, H2, E2, A2> &source) {
        if (static_cast<const void *>(&source) == static_cast<const void *>(this))
            return;
        for (auto it = source.begin(); it != source.end();) {
            if (this->emplace(std::move(*it)).second)
                it = source.erase(it);
            else
                ++it;
        }
    }

    template <typename H2, typename E2, typename A2>
    void
    merge(flat_hash_set<T, H2, E2, A2> &&source) {
        merge(source);
    }

    friend bool
    operator==(const flat_hash_set &lhs, const flat_hash_set &rhs) {
        if (lhs.size() != rhs.size())
            return false;
        for (const T &value : lhs) {
            if (rhs.find(value) == rhs.end())
                return false;
        }
        return true;
    }
    friend bool
    operator!=(const flat_hash_set &lhs, const flat_hash_set &rhs) {
        return !(lhs == rhs);
    }
};

template <typename T>
struct power_of_two_std_hash : std::hash<T> {
    typedef ska::power_of_two_hash_policy hash_policy;
};

} // end namespace ska
